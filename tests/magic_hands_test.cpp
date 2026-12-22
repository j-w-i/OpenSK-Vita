// Host tests for starting spells, race spell swapping, 1st-person magic hand animations (Healing, Flames,
// Fire-and-Forget Aimed/Self, Ward, Dual-hand), 360-degree turn stability, and 1st-person multi-cycle walk timing.
#include "oskc_world_builders.h"

#include "anim_build.h"
#include "bsa.h"
#include "common/pak_writer.h"
#include "hkx.h"
#include "hkx_bsa.h"
#include "records_convert.h"

#include <osk/hash.h>
#include <osk/records_magic.h>

extern "C" {
#include "app/app.h"
#include "app/app_magic.h"
#include "app/app_skills.h"
#include "app/fx_art.h"
#include "asset/pak.h"
#include "core/frame.h"
#include "core/mem.h"
#include "game/camera.h"
#include "game/player_body.h"
#include "ui/ui.h"
}

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace osk;
namespace esm = osk::esm;

static std::string tmp_path(const char *name) {
    char b[256];
    std::snprintf(b, sizeof b, "/tmp/osk_magic_hands_%d_%s", (int)getpid(), name);
    return b;
}

extern "C" int osk_app_player_summon(u32, u32 *, f32 *) { return 0; } // (app.c: the creatures about)
extern "C" {
void app_person_records(u32, u32, u32 *, u32 *, s32 *) {} /* everybody is their own record */
int app_person_combat_style(u32, u32, struct OskCombatStyle *) { return 0; } /* no combat styles: the defaults */
void app_phys_hit(const f32 p[3], const f32 v[3], f32 r) { (void)p; (void)v; (void)r; }
void app_phys_blast(const f32 p[3], f32 r, const f32 d[3], f32 sp, f32 up) { (void)p; (void)r; (void)d; (void)sp; (void)up; }
void app_phys_wave(const f32 o[3], const f32 d[3], f32 a, f32 b, f32 h, f32 sp, f32 up) {
    (void)o; (void)d; (void)a; (void)b; (void)h; (void)sp; (void)up;
}
}

// ---------------- Part 1: Synthetic ESM -> records.osk -> app_magic starting spells & race swap ----------------
static Bytes mgef_rec(u32 fid, const char *edid, const char *full, u32 flags, f32 base_cost, s32 skill, s32 resist_av,
                      u32 arch, s32 av, u8 cast_type, u8 delivery) {
    Bytes data(152, 0);
    std::memcpy(&data[0], &flags, 4);
    std::memcpy(&data[4], &base_cost, 4);
    std::memcpy(&data[12], &skill, 4);
    std::memcpy(&data[16], &resist_av, 4);
    std::memcpy(&data[64], &arch, 4);
    std::memcpy(&data[68], &av, 4);
    u32 ct = cast_type, dl = delivery;
    std::memcpy(&data[80], &ct, 4);
    std::memcpy(&data[84], &dl, 4);
    s32 neg1 = -1;
    std::memcpy(&data[88], &neg1, 4);
    return record("MGEF", 0, fid, cat({sub("EDID", zs(edid)), sub("FULL", zs(full)), sub("DATA", data)}));
}

static Bytes spel_rec(u32 fid, const char *edid, const char *full, u32 cost, u8 type, f32 charge_time, u8 cast_type,
                      u8 delivery, u32 equip, u32 mgef, f32 mag, u32 dur) {
    Bytes spit(36, 0);
    std::memcpy(&spit[0], &cost, 4);
    u32 tp = type, ct = cast_type, dl = delivery;
    std::memcpy(&spit[8], &tp, 4);
    std::memcpy(&spit[12], &charge_time, 4);
    std::memcpy(&spit[16], &ct, 4);
    std::memcpy(&spit[20], &dl, 4);
    Bytes efit(12, 0);
    std::memcpy(&efit[0], &mag, 4);
    std::memcpy(&efit[8], &dur, 4);
    return record("SPEL", 0, fid,
                  cat({sub("EDID", zs(edid)), sub("FULL", zs(full)), sub("ETYP", pod(equip)), sub("SPIT", spit),
                       sub("EFID", pod(mgef)), sub("EFIT", efit)}));
}

static Bytes npc_rec(u32 fid, const char *edid, u32 race, std::initializer_list<u32> spells) {
    Bytes body = cat({sub("EDID", zs(edid)), sub("RNAM", pod(race))});
    for (u32 s : spells) body = cat({body, sub("SPLO", pod(s))});
    return record("NPC_", 0, fid, body);
}

static Bytes race_rec(u32 fid, const char *edid, const char *full, std::initializer_list<u32> spells) {
    Bytes body = cat({sub("EDID", zs(edid)), sub("FULL", zs(full))});
    for (u32 s : spells) body = cat({body, sub("SPLO", pod(s))});
    return record("RACE", 0, fid, body);
}

static bool has_ui_spell(const OskUiSpell *list, u32 n, u32 form, u8 kind) {
    for (u32 i = 0; i < n; i++)
        if (list[i].form == form && list[i].kind == kind) return true;
    return false;
}

static u32 count_ui_spells(const OskUiSpell *list, u32 n, u8 kind) {
    u32 c = 0;
    for (u32 i = 0; i < n; i++)
        if (list[i].kind == kind) c++;
    return c;
}

static void test_starting_spells_and_race_swap() {
    enum : u32 {
        NPC_PLAYER = 0x00000007u,
        RACE_BRETON = 0x00013741u,
        RACE_DARK_ELF = 0x00013742u,
        RACE_HIGH_ELF = 0x00013743u,
        RACE_NORD = 0x00013746u,
        SPL_FLAMES = 0x00012FCDu,
        SPL_HEALING = 0x00012FCCu,
        SPL_FIREBOLT = 0x00012FD0u,
        SPL_SPARKS = 0x0002DD2Au,
        SPL_CANDLELIGHT = 0x00043324u,
        SPL_FURY = 0x0004DEEBu,
        SPL_CONJURE_FAMILIAR = 0x000640B6u,
        SPL_NORD_BATTLE_CRY = 0x000E40C4u,
        SPL_NORD_RESIST_FROST = 0x000AA020u,
        SPL_BRETON_RESIST_MAG = 0x000AA022u,
        MGEF_FLAMES = 0x00012F03u,
        MGEF_HEALING = 0x00012F04u,
        MGEF_FIREBOLT = 0x00012F05u,
        MGEF_SPARKS = 0x00012F06u,
        MGEF_FURY = 0x00012F07u,
        MGEF_SUMMON = 0x00012F08u,
        MGEF_CANDLE = 0x00012F09u,
        MGEF_RESIST_FROST = 0x00012F0Au,
        MGEF_RESIST_MAG = 0x00012F0Bu,
        MGEF_BATTLE_CRY = 0x00012F0Cu,
    };

    Bytes mgefs = group(label_tag("MGEF"), 0,
                        cat({mgef_rec(MGEF_FLAMES, "FireDamageConcAimed", "Fire Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
                                      1.5f, 20, 41, OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED),
                             mgef_rec(MGEF_HEALING, "RestoreHealthConcSelf", "Restore Health", 0, 1.2f, 22, -1,
                                      OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF),
                             mgef_rec(MGEF_FIREBOLT, "FireDamageFFAimed", "Fire Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
                                      1.5f, 20, 41, OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED),
                             mgef_rec(MGEF_SPARKS, "ShockDamageConcAimed", "Shock Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
                                      1.6f, 20, 42, OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED),
                             mgef_rec(MGEF_FURY, "IllusionFrenzyFFAimed", "Frenzy", OSK_MGEF_F_HOSTILE, 2.f, 21, 44,
                                      OSK_MGEF_ARCH_FRENZY, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED),
                             mgef_rec(MGEF_SUMMON, "ConjureFamiliar", "Conjure Familiar", 0, 2.f, 19, -1,
                                      OSK_MGEF_ARCH_SUMMON, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_TARGET_LOCATION),
                             mgef_rec(MGEF_CANDLE, "LightFFSelf", "Candlelight", 0, 0.5f, 18, -1,
                                      OSK_MGEF_ARCH_LIGHT, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF),
                             mgef_rec(MGEF_RESIST_FROST, "AbResistFrost", "Resist Frost", 0, 0.f, -1, -1,
                                      OSK_MGEF_ARCH_VALUE_MOD, 43, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
                             mgef_rec(MGEF_RESIST_MAG, "AbResistMagic", "Resist Magic", 0, 0.f, -1, -1,
                                      OSK_MGEF_ARCH_VALUE_MOD, 44, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
                             mgef_rec(MGEF_BATTLE_CRY, "NordBattleCry", "Battle Cry", OSK_MGEF_F_HOSTILE, 0.f, -1, -1,
                                      OSK_MGEF_ARCH_DEMORALIZE, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF)}));

    Bytes spels = group(
        label_tag("SPEL"), 0,
        cat({spel_rec(SPL_FLAMES, "Flames", "Flames", 14, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_FLAMES, 8.f, 0),
             spel_rec(SPL_HEALING, "Healing", "Healing", 12, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF,
                      OSK_EQUP_EITHER_HAND, MGEF_HEALING, 10.f, 0),
             spel_rec(SPL_FIREBOLT, "Firebolt", "Firebolt", 41, OSK_SPEL_SPELL, 0.5f, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_FIREBOLT, 25.f, 0),
             spel_rec(SPL_SPARKS, "Sparks", "Sparks", 16, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_SPARKS, 8.f, 0),
             spel_rec(SPL_FURY, "Fury", "Fury", 67, OSK_SPEL_SPELL, 0.5f, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_FURY, 6.f, 30),
             spel_rec(SPL_CONJURE_FAMILIAR, "ConjureFamiliar", "Conjure Familiar", 107, OSK_SPEL_SPELL, 0.5f,
                      OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_TARGET_LOCATION, OSK_EQUP_EITHER_HAND, MGEF_SUMMON, 1.f, 60),
             spel_rec(SPL_CANDLELIGHT, "Candlelight", "Candlelight", 21, OSK_SPEL_SPELL, 0.5f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_EITHER_HAND, MGEF_CANDLE, 1.f, 60),
             spel_rec(SPL_NORD_BATTLE_CRY, "RaceNordBattleCry", "Battle Cry", 0, OSK_SPEL_POWER, 0.f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_VOICE, MGEF_BATTLE_CRY, 99.f, 30),
             spel_rec(SPL_NORD_RESIST_FROST, "AbNordResistFrost", "Resist Frost", 0, OSK_SPEL_ABILITY, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_RESIST_FROST, 50.f, 0),
             spel_rec(SPL_BRETON_RESIST_MAG, "AbBretonResistMagic", "Resist Magic", 0, OSK_SPEL_ABILITY, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_RESIST_MAG, 25.f, 0)}));

    Bytes npcs = group(label_tag("NPC_"), 0, npc_rec(NPC_PLAYER, "Player", RACE_NORD, {SPL_FLAMES, SPL_HEALING}));
    Bytes races = group(label_tag("RACE"), 0,
                        cat({race_rec(RACE_NORD, "NordRace", "Nord", {SPL_NORD_BATTLE_CRY, SPL_NORD_RESIST_FROST}),
                             race_rec(RACE_BRETON, "BretonRace", "Breton", {SPL_BRETON_RESIST_MAG}),
                             race_rec(RACE_DARK_ELF, "DarkElfRace", "Dark Elf", {}),
                             race_rec(RACE_HIGH_ELF, "HighElfRace", "High Elf", {})}));

    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), mgefs, spels, npcs, races});
    std::string pak_path = tmp_path("records.osk");

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("magic.esm", plugin, &err));
    CHECK(lo.build(&err));
    rec::Options ropt{};
    rec::Result rres;
    CHECK(rec::convert_records(lo, nullptr, ropt, rres, &err));

    PakWriter pw;
    CHECK(pw.open(pak_path));
    for (const auto &p : rres.payloads) pw.add(p.key, p.type, p.bytes.data(), p.bytes.size());
    CHECK(pw.finish());

    osk_pak_unmount_all();
    OskPak *pak = osk_pak_mount(pak_path.c_str());
    CHECK(pak != nullptr);

    OskActorValues av{};
    av.base[OSK_AV_HEALTH] = av.cur[OSK_AV_HEALTH] = 100.f;
    av.base[OSK_AV_MAGICKA] = av.cur[OSK_AV_MAGICKA] = 100.f;
    av.base[OSK_AV_STAMINA] = av.cur[OSK_AV_STAMINA] = 100.f;

    AppMagicInit mi{};
    mi.player_av = &av;
    mi.player_race = RACE_NORD;
    app_magic_init(&mi);

    const OskUiMagic *ui = osk_app_ui_magic();
    OskUiSpell list[32];
    u32 n = ui->list(list, 32);

    // Nord starts with ONLY Flames + Healing (NO Firebolt, NO Sparks, NO Candlelight!)
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 2);
    CHECK(has_ui_spell(list, n, SPL_FLAMES, OSK_UI_SPELL));
    CHECK(has_ui_spell(list, n, SPL_HEALING, OSK_UI_SPELL));
    CHECK(!has_ui_spell(list, n, SPL_FIREBOLT, OSK_UI_SPELL));
    CHECK(!has_ui_spell(list, n, SPL_SPARKS, OSK_UI_SPELL));
    CHECK(!has_ui_spell(list, n, SPL_CANDLELIGHT, OSK_UI_SPELL));
    CHECK(has_ui_spell(list, n, SPL_NORD_BATTLE_CRY, OSK_UI_POWER));

    // Switch to Breton -> adds Conjure Familiar, removes Battle Cry
    app_magic_set_race(RACE_BRETON);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 3);
    CHECK(has_ui_spell(list, n, SPL_CONJURE_FAMILIAR, OSK_UI_SPELL));
    CHECK(!has_ui_spell(list, n, SPL_NORD_BATTLE_CRY, OSK_UI_POWER));

    // Switch to Dark Elf -> swaps Conjure Familiar out, adds Sparks
    app_magic_set_race(RACE_DARK_ELF);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 3);
    CHECK(!has_ui_spell(list, n, SPL_CONJURE_FAMILIAR, OSK_UI_SPELL));
    CHECK(has_ui_spell(list, n, SPL_SPARKS, OSK_UI_SPELL));

    // Switch to High Elf -> swaps Sparks out, adds Fury
    app_magic_set_race(RACE_HIGH_ELF);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 3);
    CHECK(!has_ui_spell(list, n, SPL_SPARKS, OSK_UI_SPELL));
    CHECK(has_ui_spell(list, n, SPL_FURY, OSK_UI_SPELL));

    // Switch back to Nord -> removes Fury, back to Flames + Healing only
    app_magic_set_race(RACE_NORD);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 2);
    CHECK(!has_ui_spell(list, n, SPL_FURY, OSK_UI_SPELL));

    // Learn & unlearn Firebolt explicitly
    CHECK(app_magic_learn(SPL_FIREBOLT) == 1);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 3 && has_ui_spell(list, n, SPL_FIREBOLT, OSK_UI_SPELL));
    CHECK(app_magic_unlearn(SPL_FIREBOLT) == 1);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 2 && !has_ui_spell(list, n, SPL_FIREBOLT, OSK_UI_SPELL));

    // New game resets to player base + race and leaves the voice slot unequipped (no Unrelenting Force at level 1!)
    CHECK(app_magic_learn(SPL_FIREBOLT) == 1);
    app_magic_new_game(RACE_NORD);
    n = ui->list(list, 32);
    CHECK(count_ui_spells(list, n, OSK_UI_SPELL) == 2 && !has_ui_spell(list, n, SPL_FIREBOLT, OSK_UI_SPELL));
    CHECK(app_magic_state()->shout == nullptr);

    app_magic_shutdown();
    osk_pak_unmount_all();
    std::remove(pak_path.c_str());
}

// ---------------- Part 2: Synthetic 1st-person magic skeleton & clips -> player_body ----------------
static oskanim::HkxSkeleton make_1p_skel() {
    using namespace oskanim;
    HkxSkeleton sk;
    sk.name = "1p_test";
    struct BDef { const char *name; s16 parent; f32 x, y, z; };
    static const BDef defs[] = {
        {"NPC Root [Root]", -1, 0, 0, 0},
        {"Camera1st [Cam1]", 0, 0, 0, 120.5f},
        {"NPC Spine2 [Spn2]", 0, 0, 0, 100.f},
        {"NPC L Clavicle [LClv]", 2, -10.f, 0, 10.f},
        {"NPC L Hand [LHnd]", 3, -10.f, 20.f, -10.f},
        {"NPC L MagicNode [LMag]", 4, 0, 5.f, 0},
        {"SHIELD", 4, 0, 0, -5.f},
        {"NPC R Clavicle [RClv]", 2, 10.f, 0, 10.f},
        {"NPC R Hand [RHnd]", 7, 10.f, 20.f, -10.f},
        {"NPC R MagicNode [RMag]", 8, 0, 5.f, 0},
        {"WEAPON", 8, 0, 0, -5.f},
    };
    for (const auto &d : defs) {
        sk.bones.push_back(d.name);
        sk.parents.push_back(d.parent);
        HkxQs q;
        q.t[0] = d.x; q.t[1] = d.y; q.t[2] = d.z;
        sk.ref_pose.push_back(q);
    }
    return sk;
}

// Build a clip where left hand (bone 4) and right hand (bone 8) sit at specific camera-relative offsets (or move linearly).
static std::vector<u8> make_1p_clip(const oskanim::HkxSkeleton &sk, u64 skel_key, f32 dur, const f32 l0[3], const f32 l1[3],
                                    const f32 r0[3], const f32 r1[3]) {
    using namespace oskanim;
    const u32 T = (u32)sk.bones.size();
    const u32 F = 10;
    HkxSplineAnim a;
    a.num_tracks = T;
    a.num_frames = F;
    a.num_blocks = 1;
    a.max_frames_per_block = F + 1;
    a.duration = dur;
    a.block_duration = dur;
    a.frame_duration = dur / (f32)(F - 1);
    a.blocks.resize(1);
    a.blocks[0].resize(T);
    for (u32 t = 0; t < T; t++) {
        HkxTrackBlock &tb = a.blocks[0][t];
        HkxCurve *cv[3] = {&tb.pos, &tb.rot, &tb.scl};
        int dims[3] = {3, 4, 3};
        for (int c = 0; c < 3; c++) {
            cv[c]->degree = 1;
            cv[c]->dims = dims[c];
            cv[c]->knots.push_back(0);
            for (u32 f = 0; f < F; f++) cv[c]->knots.push_back((f32)f);
            cv[c]->knots.push_back((f32)(F - 1));
        }
        for (u32 f = 0; f < F; f++) {
            f32 u = (f32)f / (f32)(F - 1);
            f32 tx = sk.ref_pose[t].t[0], ty = sk.ref_pose[t].t[1], tz = sk.ref_pose[t].t[2];
            if (t == 4) { // LHnd local (parent LClv is at (-10, 0, 110); LMag adds +5 on Y)
                tx = (l0[0] + (l1[0] - l0[0]) * u) - (-10.f);
                ty = (l0[1] + (l1[1] - l0[1]) * u) - 5.f;
                tz = (l0[2] + (l1[2] - l0[2]) * u) - (110.f - 120.5f);
            } else if (t == 8) { // RHnd local (parent RClv is at (+10, 0, 110); RMag adds +5 on Y)
                tx = (r0[0] + (r1[0] - r0[0]) * u) - 10.f;
                ty = (r0[1] + (r1[1] - r0[1]) * u) - 5.f;
                tz = (r0[2] + (r1[2] - r0[2]) * u) - (110.f - 120.5f);
            }
            tb.pos.cps.insert(tb.pos.cps.end(), {tx, ty, tz});
            tb.rot.cps.insert(tb.rot.cps.end(), {0.f, 0.f, 0.f, 1.f});
            tb.scl.cps.insert(tb.scl.cps.end(), {1.f, 1.f, 1.f});
        }
    }
    AnimBuildOptions opt;
    HkxBinding bind;
    std::string err;
    auto out = anim_build_oska(sk, skel_key, a, bind, opt, nullptr, &err);
    CHECK(!out.empty());
    return out;
}

static void world_to_cam(const OskFrameView *v, const f32 p[3], f32 out[3]) {
    for (int r = 0; r < 3; r++)
        out[r] = v->view[r * 4 + 0] * p[0] + v->view[r * 4 + 1] * p[1] + v->view[r * 4 + 2] * p[2] + v->view[r * 4 + 3];
}

static void test_fp_magic_hands_and_turning() {
    auto sk = make_1p_skel();
    oskanim::AnimBuildOptions opt;
    auto osks = oskanim::anim_build_osks(sk, opt);

    const char *H1 = "meshes/actors/character/_1stperson/animations/";
    const char *SK1 = "meshes/actors/character/_1stperson/characterassets/skeletonfirst.hkx";
    const u64 skel_key = osk_path_key(SK1);
    std::string pak_path = tmp_path("fp_magic.osk");
    PakWriter pw;
    CHECK(pw.open(pak_path));
    pw.add(skel_key, OSK_ASSET_ANIM, osks.data(), osks.size());

    auto add_c = [&](const char *name, f32 dur, const f32 l0[3], const f32 l1[3], const f32 r0[3], const f32 r1[3]) {
        std::string p = std::string(H1) + name + ".hkx";
        auto blob = make_1p_clip(sk, skel_key, dur, l0, l1, r0, r1);
        pw.add(osk_path_key(p.c_str()), OSK_ASSET_ANIM, blob.data(), blob.size());
    };

    // Distinct, easily verifiable camera-relative LMag/RMag coordinates (x=right, y=forward, z=up relative to Cam1)
    const f32 L_MT[3] = {-20, 10, -50}, R_MT[3] = {20, 10, -50};          // relaxed off-screen
    const f32 L_1HM[3] = {-23, 19, -31}, R_1HM[3] = {15, 25, -18};        // sword+shield (left offscreen!)
    const f32 L_H2H[3] = {-14, 24, -12}, R_H2H[3] = {14, 24, -12};        // punching fists
    const f32 L_MAG[3] = {-20, 32, -16}, R_MAG[3] = {20, 32, -16};        // open-palm magic idle
    const f32 L_HEAL_PRE[3] = {-18, 36, -8}, L_HEAL_CON[3] = {-18, 39, 5}; // Healing self concentration!
    const f32 R_FIRE_PRE[3] = {16, 40, -10}, R_FIRE_CON[3] = {12, 48, -6}; // Flames aimed concentration!
    const f32 R_FF_CHG[3] = {22, 28, -4}, R_FF_RDY[3] = {18, 34, 0}, R_FF_REL[3] = {8, 52, -2};
    const f32 L_SFF_CHG[3] = {-22, 30, 2}, L_SFF_RDY[3] = {-16, 34, 8}, L_SFF_REL[3] = {-10, 40, 12};
    const f32 L_WARD_CHG[3] = {-14, 34, -4}, L_WARD_LOOP[3] = {-8, 42, 2}, L_WARD_PRE[3] = {-11, 38, -1};
    const f32 L_DUAL_CON[3] = {-5, 42, -4}, R_DUAL_CON[3] = {5, 42, -4};   // converged dmagaimconloop!
    const f32 L_WALK0[3] = {-20, 32, -16}, L_WALK1[3] = {-20, 32, -6}; // +10 units over 8.0 s

    add_c("mt_idle", 2.f, L_MT, L_MT, R_MT, R_MT);
    add_c("1hm_idle", 2.f, L_1HM, L_1HM, R_1HM, R_1HM);
    add_c("h2h_idle", 2.f, L_H2H, L_H2H, R_H2H, R_H2H);
    add_c("1hm_1stp_walk", 11.67f, L_1HM, L_1HM, R_1HM, R_1HM);
    add_c("mlh_idle", 2.f, L_MAG, L_MAG, R_MT, R_MT);
    add_c("mrh_idle", 2.f, L_MT, L_MT, R_MAG, R_MAG);
    add_c("dualmagic_idle", 2.f, L_MAG, L_MAG, R_MAG, R_MAG);
    add_c("magic_lhand_1stp_walk", 8.0f, L_WALK0, L_WALK1, R_MT, R_MT);
    add_c("mlh_preselfcon", 0.3f, L_HEAL_PRE, L_HEAL_PRE, R_MT, R_MT);
    add_c("mlh_selfconcentration", 2.f, L_HEAL_CON, L_HEAL_CON, R_MT, R_MT);
    add_c("mrh_preaimedcon", 0.3f, L_MT, L_MT, R_FIRE_PRE, R_FIRE_PRE);
    add_c("mrh_aimedconcentration", 2.f, L_MT, L_MT, R_FIRE_CON, R_FIRE_CON);
    add_c("mrh_precharge", 0.3f, L_MT, L_MT, R_FF_CHG, R_FF_CHG);
    add_c("mrh_chargeloop", 1.f, L_MT, L_MT, R_FF_CHG, R_FF_CHG);
    add_c("mrh_readyloop", 1.f, L_MT, L_MT, R_FF_RDY, R_FF_RDY);
    add_c("mrh_release", 0.6f, L_MT, L_MT, R_FF_REL, R_FF_REL);
    add_c("mlh_selfprecharge", 0.3f, L_SFF_CHG, L_SFF_CHG, R_MT, R_MT);
    add_c("mlh_selfchargeloop", 1.f, L_SFF_CHG, L_SFF_CHG, R_MT, R_MT);
    add_c("mlh_selfreadyloop", 1.f, L_SFF_RDY, L_SFF_RDY, R_MT, R_MT);
    add_c("mlh_selfrelease", 0.6f, L_SFF_REL, L_SFF_REL, R_MT, R_MT);
    add_c("mlh_wardcharge", 0.5f, L_WARD_CHG, L_WARD_CHG, R_MT, R_MT);
    add_c("mlh_wardloop", 1.f, L_WARD_LOOP, L_WARD_LOOP, R_MT, R_MT);
    add_c("mlh_prewardloop", 0.2333f, L_WARD_PRE, L_WARD_PRE, R_MT, R_MT);
    add_c("mlh_equip", 0.5f, L_MT, L_MAG, R_MT, R_MT);
    add_c("mrh_equip", 0.5f, L_MT, L_MT, R_MT, R_MAG);
    add_c("mrh_and_mlh_equip", 0.5f, L_MT, L_MAG, R_MT, R_MAG);
    add_c("dmagaimconloop", 2.f, L_DUAL_CON, L_DUAL_CON, R_DUAL_CON, R_DUAL_CON);

    CHECK(pw.finish());

    osk_pak_unmount_all();
    OskPak *pak = osk_pak_mount(pak_path.c_str());
    CHECK(pak != nullptr);

    OskBodyConfig cfg{};
    osk_body_default_config(&cfg);
    CHECK(osk_body_init(&cfg) == OSK_OK);

    OskBodyFrame bf{};
    bf.grounded = 1;
    bf.first_person = 1;
    bf.weapon_drawn = 1;
    bf.eye[0] = 100.f; bf.eye[1] = 200.f; bf.eye[2] = 300.f;

    auto step_body = [&](int frames, f32 dt = 1.f / 60.f) {
        for (int i = 0; i < frames; i++) osk_body_update(&bf, dt);
    };

    // 1. Healing in Left hand only (unarmed): left hand uses mlh_idle (NOT 1hm_idle offscreen z=-31, NOT h2h fist!)
    OskBodyMagicHand hands[2]{};
    hands[0].state = OSK_BODY_MAG_IDLE;
    hands[0].kind = OSK_BODY_MAG_SELF_CONC;
    osk_body_set_magic_state(hands);
    step_body(20);
    f32 pL[3]{}, pR[3]{};
    CHECK(osk_body_hand_pos(0, pL));
    CHECK(osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[0] - bf.eye[0], L_MAG[0], 0.5f);
    CHECK_NEAR(pL[1] - bf.eye[1], L_MAG[1], 0.5f);
    CHECK_NEAR(pL[2] - bf.eye[2], L_MAG[2], 0.5f);
    // Empty right hand relaxes to mt_idle (z = -50 - 5 from WEAPON bone), NOT punching h2h_idle (z = -12)
    CHECK(pR[2] - bf.eye[2] < -40.f);

    // 2. Cast Healing (Left: SELF_CONC) -> pre-selfcon -> selfconcentration!
    hands[0].state = OSK_BODY_MAG_CASTING;
    hands[0].t = 0.05f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL));
    CHECK_NEAR(pL[2] - bf.eye[2], L_HEAL_PRE[2], 0.5f);
    hands[0].t = 0.6f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL));
    CHECK_NEAR(pL[2] - bf.eye[2], L_HEAL_CON[2], 0.5f);

    // 3. Dual magic: cast Flames in Right hand (AIMED_CONC) simultaneously while Healing in Left!
    hands[1].state = OSK_BODY_MAG_CASTING;
    hands[1].kind = OSK_BODY_MAG_AIMED_CONC;
    hands[1].t = 0.6f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[2] - bf.eye[2], L_HEAL_CON[2], 0.5f);
    CHECK_NEAR(pR[1] - bf.eye[1], R_FIRE_CON[1], 0.5f);
    CHECK_NEAR(pR[2] - bf.eye[2], R_FIRE_CON[2], 0.5f);

    // 4. Fire-and-Forget Aimed (Firebolt: R) & Fire-and-Forget Self (L): CHARGING -> READY -> RELEASE follow-through
    hands[0].kind = OSK_BODY_MAG_SELF_FF;
    hands[0].state = OSK_BODY_MAG_CHARGING;
    hands[0].t = 0.5f;
    hands[1].kind = OSK_BODY_MAG_AIMED_FF;
    hands[1].state = OSK_BODY_MAG_CHARGING;
    hands[1].t = 0.5f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[2] - bf.eye[2], L_SFF_CHG[2], 0.5f);
    CHECK_NEAR(pR[2] - bf.eye[2], R_FF_CHG[2], 0.5f);

    hands[0].state = OSK_BODY_MAG_READY;
    hands[1].state = OSK_BODY_MAG_READY;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[2] - bf.eye[2], L_SFF_RDY[2], 0.5f);
    CHECK_NEAR(pR[2] - bf.eye[2], R_FF_RDY[2], 0.5f); /* magicbehavior: MRh_AimedReadyState plays MRh_ReadyLoop */

    hands[0].state = OSK_BODY_MAG_RELEASE;
    hands[1].state = OSK_BODY_MAG_RELEASE;
    osk_body_set_magic_state(hands);
    step_body(15);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[2] - bf.eye[2], L_SFF_REL[2], 0.5f);
    CHECK_NEAR(pR[1] - bf.eye[1], R_FF_REL[1], 0.5f);

    // 5. Ward (Left hand: WARD): MLh_Ward_Behavior: charging -> MLh_WardCharge; cast -> MLh_PreWardLoop (0.233 s) -> MLh_WardLoop
    hands[0].kind = OSK_BODY_MAG_WARD;
    hands[0].state = OSK_BODY_MAG_CHARGING;
    hands[0].t = 0.6f;
    hands[1].state = OSK_BODY_MAG_IDLE;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL));
    CHECK_NEAR(pL[2] - bf.eye[2], L_WARD_CHG[2], 0.5f);
    hands[0].state = OSK_BODY_MAG_CASTING;
    hands[0].t = 0.1f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL));
    CHECK_NEAR(pL[2] - bf.eye[2], L_WARD_PRE[2], 0.5f);
    hands[0].t = 0.6f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL));
    CHECK_NEAR(pL[2] - bf.eye[2], L_WARD_LOOP[2], 0.5f);

    // 5b. Synchronized Dual-Cast (AIMED_CONC with dual=1): both hands converge to dmagaimconloop!
    hands[0].kind = OSK_BODY_MAG_AIMED_CONC;
    hands[0].state = OSK_BODY_MAG_CASTING;
    hands[0].dual = 1;
    hands[0].t = 0.6f;
    hands[1].kind = OSK_BODY_MAG_AIMED_CONC;
    hands[1].state = OSK_BODY_MAG_CASTING;
    hands[1].dual = 1;
    hands[1].t = 0.6f;
    osk_body_set_magic_state(hands);
    step_body(20);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    CHECK_NEAR(pL[0] - bf.eye[0], L_DUAL_CON[0], 0.5f);
    CHECK_NEAR(pR[0] - bf.eye[0], R_DUAL_CON[0], 0.5f);
    hands[0].dual = hands[1].dual = 0;

    // 6. 360-degree Turn & Pitch Stability: camera-space hand coords must be strictly invariant (no vertical flick!)
    hands[0].kind = OSK_BODY_MAG_SELF_CONC;
    hands[0].state = OSK_BODY_MAG_CASTING;
    hands[0].t = 0.6f;
    hands[1].kind = OSK_BODY_MAG_AIMED_CONC;
    hands[1].state = OSK_BODY_MAG_CASTING;
    hands[1].t = 0.6f;
    osk_body_set_magic_state(hands);
    bf.yaw = 0.f; bf.pitch = 0.f;
    step_body(20);

    OskGameSettings gs{};
    osk_game_settings_defaults(&gs);
    OskCamera cam{};
    osk_camera_init(&cam, &gs, 0.f);
    cam.mode = OSK_CAMERA_FIRST;
    std::memcpy(cam.pos, bf.eye, sizeof cam.pos);
    OskFrameView fv{};
    osk_camera_frame_view(&cam, &fv);
    CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
    f32 refL[3]{}, refR[3]{};
    world_to_cam(&fv, pL, refL);
    world_to_cam(&fv, pR, refR);

    f32 max_err = 0.f;
    const f32 pitches[5] = {-0.8f, -0.4f, 0.f, 0.4f, 0.8f};
    for (int pi = 0; pi < 5; pi++) {
        for (int yi = 0; yi < 36; yi++) {
            f32 yaw = -3.14159265f + (f32)yi * (2.f * 3.14159265f / 36.f);
            bf.yaw = cam.yaw = yaw;
            bf.pitch = cam.pitch = pitches[pi];
            osk_body_update(&bf, 1.f / 60.f);
            osk_camera_frame_view(&cam, &fv);
            CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
            f32 cL[3]{}, cR[3]{};
            world_to_cam(&fv, pL, cL);
            world_to_cam(&fv, pR, cR);
            for (int k = 0; k < 3; k++) {
                f32 eL = std::fabs(cL[k] - refL[k]), eR = std::fabs(cR[k] - refR[k]);
                if (eL > max_err) max_err = eL;
                if (eR > max_err) max_err = eR;
            }
        }
    }
    CHECK(max_err < 1e-3f);

    // 7. 1st-person multi-cycle walk clip (8.0s): advances at ~1x real time, NOT 10x speed!
    bf.yaw = 0.f; bf.pitch = 0.f;
    hands[0].state = OSK_BODY_MAG_IDLE;
    hands[1].state = OSK_BODY_MAG_NONE;
    osk_body_set_magic_state(hands);
    step_body(20);
    bf.speed = 110.f;
    step_body(60); // 1.0 s of walking -> should advance ~1.0s into 8.0s clip (+1.25 u), NOT wrap/jump +8..10 u!
    CHECK(osk_body_hand_pos(0, pL));
    f32 dz = (pL[2] - bf.eye[2]) - L_WALK0[2];
    CHECK(dz > 0.5f && dz < 3.0f);

    osk_body_shutdown();
    osk_pak_unmount_all();
    std::remove(pak_path.c_str());
}

// ---------------- Part 2b: the third-person body: sprint with nothing drawn, and the beast races' tail ----------------
static const char *const SK3 = "meshes/actors/character/character assets/skeleton.hkx";
static const char *const H3 = "meshes/actors/character/animations/";

static void body_3p_mount(const std::string &path, const oskanim::HkxSkeleton &sk, const char *const *names, const f32 (*left)[3], size_t n) {
    const f32 R[3] = {20, 10, -50};
    oskanim::AnimBuildOptions opt;
    auto osks = oskanim::anim_build_osks(sk, opt);
    PakWriter pw;
    CHECK(pw.open(path));
    pw.add(osk_path_key(SK3), OSK_ASSET_ANIM, osks.data(), osks.size());
    for (size_t i = 0; i < n; i++) {
        auto blob = make_1p_clip(sk, osk_path_key(SK3), 1.f, left[i], left[i], R, R);
        pw.add(osk_path_key((std::string(H3) + names[i] + ".hkx").c_str()), OSK_ASSET_ANIM, blob.data(), blob.size());
    }
    CHECK(pw.finish());
    osk_pak_unmount_all();
    CHECK(osk_pak_mount(path.c_str()) != nullptr);
    OskBodyConfig cfg{};
    osk_body_default_config(&cfg);
    CHECK(osk_body_init(&cfg) == OSK_OK);
}

static void test_3p_sprint_pose() {
    const char *names[] = {"male/mt_idle", "male/mt_walkforward", "male/mt_runforward", "mt_sprintforwardsword", "male/mt_sprintforward"};
    const f32 left[][3] = {{-20, 10, -50}, {-20, 12, -50}, {-20, 14, -50}, {-20, 25, -20}, {-20, 40, -35}};
    const f32 sword_y = 25.f, free_y = 40.f;
    const std::string path = tmp_path("body3p.osk");
    auto sprint_left_y = [&](int drawn) {
        OskBodyFrame bf{};
        bf.grounded = bf.sprinting = 1;
        bf.speed = 500.f;
        bf.weapon_drawn = (u8)drawn;
        for (int i = 0; i < 60; i++) osk_body_update(&bf, 1.f / 60.f);
        f32 p[3]{};
        CHECK(osk_body_hand_pos(0, p));
        return p[1];
    };
    body_3p_mount(path, make_1p_skel(), names, left, 5);
    const f32 hand = 5.f; // the clips are laid out for the magic node, 5 ahead of the hand
    CHECK_NEAR(sprint_left_y(0), free_y - hand, 0.5f);  // sheathed: arms free
    CHECK_NEAR(sprint_left_y(1), sword_y - hand, 0.5f); // drawn: the weapon's
    CHECK_NEAR(sprint_left_y(0), free_y - hand, 0.5f);  // and back
    osk_body_shutdown();
    body_3p_mount(path, make_1p_skel(), names, left, 4); // data without the clip: the other one, not a plain run
    CHECK_NEAR(sprint_left_y(0), sword_y - hand, 0.5f);
    osk_body_shutdown();
    osk_pak_unmount_all();
    std::remove(path.c_str());
}

static void test_tail_gait_change() {
    auto sk = make_1p_skel();
    auto add = [&](const std::string &name, int parent, f32 y, f32 z) {
        oskanim::HkxQs q;
        q.t[0] = 0; q.t[1] = y; q.t[2] = z;
        sk.bones.push_back(name);
        sk.parents.push_back((s16)parent);
        sk.ref_pose.push_back(q);
    };
    sk.bones.pop_back(); sk.parents.pop_back(); sk.ref_pose.pop_back(); // WEAPON goes on the tail's tip: its place can be asked for
    for (int i = 1; i <= 5; i++) add("TailBone0" + std::to_string(i), i == 1 ? 0 : (int)sk.bones.size() - 1, i == 1 ? -10.f : 0.f, i == 1 ? 70.f : 10.f);
    add("WEAPON", (int)sk.bones.size() - 1, 0.f, 10.f);
    const char *names[] = {"male/mt_idle", "male/mt_walkforward", "male/mt_runforward"};
    const f32 left[][3] = {{-20, 10, -50}, {-20, 12, -50}, {-20, 14, -50}};
    const std::string path = tmp_path("tail3p.osk");
    body_3p_mount(path, sk, names, left, 3);
    OskBodyFrame bf{};
    bf.grounded = 1;
    f32 last[3]{};
    auto step = [&]() { // how far the tip went sideways
        f32 p[3]{};
        osk_body_update(&bf, 1.f / 60.f);
        CHECK(osk_body_hand_pos(1, p));
        const f32 d = std::fabs(p[0] - last[0]);
        std::memcpy(last, p, sizeof last);
        return d;
    };
    for (int i = 0; i < 60 * 600; i++) step(); // ten minutes into the game
    f32 steady = 0.f, change = 0.f;
    bf.speed = 100.f;
    for (int i = 0; i < 60; i++) change = std::fmax(change, step());
    for (int i = 0; i < 240; i++) steady = std::fmax(steady, step());
    bf.speed = 0.f;
    for (int i = 0; i < 60; i++) change = std::fmax(change, step());
    CHECK(steady > 0.1f); // it does sway
    CHECK(change < steady * 1.3f);
    osk_body_shutdown();
    osk_pak_unmount_all();
    std::remove(path.c_str());
}

// ---------------- Part 3: Optional real Skyrim LE 1st-person magic clips verification ----------------
static void test_real_skyrim_1p_magic_clips() {
    const char *bsa_path = "/Users/jwalr/Library/Application Support/Steam/steamapps/common/Skyrim/Data/Skyrim - Animations.bsa";
    struct stat st{};
    if (stat(bsa_path, &st) != 0) {
        std::printf("magic_hands_test: skipping real Skyrim BSA check (not installed)\n");
        return;
    }
    oskanim::HkxBsa bsa;
    std::string err;
    if (!bsa.open(bsa_path, &err)) return;

    const char *SK1 = "meshes/actors/character/_1stperson/characterassets/skeletonfirst.hkx";
    const char *H1 = "meshes/actors/character/_1stperson/animations/";
    const auto *sk_f = bsa.find(SK1);
    CHECK(sk_f != nullptr);
    if (!sk_f) return;
    std::vector<u8> raw;
    CHECK(bsa.extract(*sk_f, raw, &err));
    oskanim::HkxPack spk;
    CHECK(spk.parse(std::move(raw), &err));
    std::vector<oskanim::HkxSkeleton> sks;
    CHECK(oskanim::hkx_read_skeletons(spk, sks, &err) && !sks.empty());
    oskanim::HkxSkeleton sk = sks.back();
    for (const auto &s : sks) if (s.bones.size() > sk.bones.size()) sk = s;
    oskanim::AnimBuildOptions opt;
    auto osks = oskanim::anim_build_osks(sk, opt);
    const u64 skel_key = osk_path_key(SK1);

    std::string pak_path = tmp_path("real_fp_magic.osk");
    PakWriter pw;
    CHECK(pw.open(pak_path));
    pw.add(skel_key, OSK_ASSET_ANIM, osks.data(), osks.size());
    const char *clips[] = {
        "mt_idle", "1hm_idle", "h2h_idle", "mlh_idle", "mrh_idle", "dualmagic_idle",
        "mlh_preselfcon", "mlh_selfconcentration", "mrh_preaimedcon", "mrh_aimedconcentration",
        "mlh_selfrelease", "mrh_release", "mlh_equip", "mrh_equip", "mrh_and_mlh_equip",
        "dmagaimconloop", "dmagaimconcharge", "dmagaimrelease",
    };
    for (const char *c : clips) {
        std::string p = std::string(H1) + c + ".hkx";
        const auto *cf = bsa.find(p);
        CHECK(cf != nullptr);
        if (!cf) continue;
        std::vector<u8> cb;
        CHECK(bsa.extract(*cf, cb, &err));
        oskanim::HkxPack apk;
        CHECK(apk.parse(std::move(cb), &err));
        oskanim::HkxSplineAnim anim;
        oskanim::HkxBinding bind;
        CHECK(oskanim::hkx_read_animation(apk, anim, bind, &err));
        auto oska = oskanim::anim_build_oska(sk, skel_key, anim, bind, opt, nullptr, &err);
        CHECK(!oska.empty());
        pw.add(osk_path_key(p.c_str()), OSK_ASSET_ANIM, oska.data(), oska.size());
    }

    CHECK(pw.finish());
    osk_pak_unmount_all();
    OskPak *pak = osk_pak_mount(pak_path.c_str());
    CHECK(pak != nullptr);

    OskBodyConfig cfg{};
    osk_body_default_config(&cfg);
    CHECK(osk_body_init(&cfg) == OSK_OK);

    OskBodyFrame bf{};
    bf.grounded = 1;
    bf.first_person = 1;
    bf.weapon_drawn = 1;
    bf.eye[0] = 50.f; bf.eye[1] = -80.f; bf.eye[2] = 140.f;

    // Baseline 1hm_idle (no magic): left hand SHIELD bone sits far below camera (z ~ -31, offscreen)
    osk_body_set_magic_hands(0, 0);
    for (int i = 0; i < 10; i++) osk_body_update(&bf, 1.f / 60.f);
    f32 pL_1hm[3]{};
    CHECK(osk_body_hand_pos(0, pL_1hm));
    f32 z_1hm = pL_1hm[2] - bf.eye[2];
    CHECK(z_1hm < -25.f);

    // Equip Healing in Left hand + Flames in Right hand (idle -> visibly raised in front of camera!)
    OskBodyMagicHand hands[2]{};
    hands[0].state = OSK_BODY_MAG_IDLE;
    hands[0].kind = OSK_BODY_MAG_SELF_CONC;
    hands[1].state = OSK_BODY_MAG_IDLE;
    hands[1].kind = OSK_BODY_MAG_AIMED_CONC;
    osk_body_set_magic_state(hands);
    for (int i = 0; i < 20; i++) osk_body_update(&bf, 1.f / 60.f);
    f32 pL_idle[3]{}, pR_idle[3]{};
    CHECK(osk_body_hand_pos(0, pL_idle) && osk_body_hand_pos(1, pR_idle));
    f32 z_heal_idle = pL_idle[2] - bf.eye[2];
    CHECK(z_heal_idle > -20.f); // raised into view (was < -25 in 1hm_idle!)
    CHECK(pL_idle[1] - bf.eye[1] > 25.f && pR_idle[1] - bf.eye[1] > 25.f); // in front of camera

    // Cast Healing (Left) + Flames (Right): Healing hand raises significantly higher into view!
    // Also verify Frame-0 responsiveness (moves on the very first 1/60s step — zero 1-frame dead freeze!).
    hands[0].state = OSK_BODY_MAG_CASTING;
    hands[0].t = 0.2f;
    hands[1].state = OSK_BODY_MAG_CASTING;
    hands[1].t = 0.2f;
    osk_body_set_magic_state(hands);
    osk_body_update(&bf, 1.f / 60.f);
    f32 pL_f0[3]{}, pR_f0[3]{};
    CHECK(osk_body_hand_pos(0, pL_f0) && osk_body_hand_pos(1, pR_f0));
    const f32 d0_L = std::hypot(pL_f0[0] - pL_idle[0], std::hypot(pL_f0[1] - pL_idle[1], pL_f0[2] - pL_idle[2]));
    const f32 d0_R = std::hypot(pR_f0[0] - pR_idle[0], std::hypot(pR_f0[1] - pR_idle[1], pR_f0[2] - pR_idle[2]));
    CHECK(d0_L > 0.05f || d0_R > 0.05f); // moves on frame 0 (no dead frozen snapshot frame!)
    hands[0].t = 0.8f;
    hands[1].t = 0.8f;
    osk_body_set_magic_state(hands);
    for (int i = 0; i < 20; i++) osk_body_update(&bf, 1.f / 60.f);
    f32 pL_cast[3]{}, pR_cast[3]{};
    CHECK(osk_body_hand_pos(0, pL_cast) && osk_body_hand_pos(1, pR_cast));
    f32 z_heal_cast = pL_cast[2] - bf.eye[2];
    CHECK(z_heal_cast > z_heal_idle + 5.f); // Healing raises left palm prominently up into camera view!
    std::printf("real Skyrim 1P magic: 1hm L.z=%.1f -> Healing idle L.z=%.1f -> Healing cast L.z=%.1f (frame0 dL=%.2f dR=%.2f), Flames cast R=(%.1f, %.1f, %.1f)\n",
                (double)z_1hm, (double)z_heal_idle, (double)z_heal_cast, (double)d0_L, (double)d0_R,
                (double)(pR_cast[0] - bf.eye[0]), (double)(pR_cast[1] - bf.eye[1]), (double)(pR_cast[2] - bf.eye[2]));

    // Dual-cast Flames (real dmagaimconloop): hands converge closer together than idle!
    hands[0].kind = hands[1].kind = OSK_BODY_MAG_AIMED_CONC;
    hands[0].state = hands[1].state = OSK_BODY_MAG_CASTING;
    hands[0].dual = hands[1].dual = 1;
    hands[0].t = hands[1].t = 0.8f;
    osk_body_set_magic_state(hands);
    for (int i = 0; i < 20; i++) osk_body_update(&bf, 1.f / 60.f);
    f32 pL_dual[3]{}, pR_dual[3]{};
    CHECK(osk_body_hand_pos(0, pL_dual) && osk_body_hand_pos(1, pR_dual));
    f32 sep_idle = std::fabs(pR_idle[0] - pL_idle[0]);
    f32 sep_dual = std::fabs(pR_dual[0] - pL_dual[0]);
    CHECK(sep_dual < sep_idle - 3.f);
    std::printf("real Skyrim 1P dual-cast: idle hand sep=%.1f -> dmagaimconloop sep=%.1f\n", (double)sep_idle, (double)sep_dual);
    hands[0].dual = hands[1].dual = 0;
    hands[0].kind = OSK_BODY_MAG_SELF_CONC;
    osk_body_set_magic_state(hands);
    for (int i = 0; i < 20; i++) osk_body_update(&bf, 1.f / 60.f);

    // 360-degree yaw + pitch turn check on real Skyrim clips
    OskGameSettings gs{};
    osk_game_settings_defaults(&gs);
    OskCamera cam{};
    osk_camera_init(&cam, &gs, 0.f);
    cam.mode = OSK_CAMERA_FIRST;
    std::memcpy(cam.pos, bf.eye, sizeof cam.pos);
    OskFrameView fv{};
    osk_camera_frame_view(&cam, &fv);
    f32 refL[3]{}, refR[3]{};
    world_to_cam(&fv, pL_cast, refL);
    world_to_cam(&fv, pR_cast, refR);
    f32 max_err = 0.f;
    for (int yi = 0; yi < 18; yi++) {
        f32 yaw = -3.14159265f + (f32)yi * (2.f * 3.14159265f / 18.f);
        bf.yaw = cam.yaw = yaw;
        bf.pitch = cam.pitch = (yi % 2) ? 0.35f : -0.35f;
        osk_body_update(&bf, 0.f); // zero dt isolates pure turn invariance
        osk_camera_frame_view(&cam, &fv);
        f32 pL[3]{}, pR[3]{}, cL[3]{}, cR[3]{};
        CHECK(osk_body_hand_pos(0, pL) && osk_body_hand_pos(1, pR));
        world_to_cam(&fv, pL, cL);
        world_to_cam(&fv, pR, cR);
        for (int k = 0; k < 3; k++) {
            f32 eL = std::fabs(cL[k] - refL[k]), eR = std::fabs(cR[k] - refR[k]);
            if (eL > max_err) max_err = eL;
            if (eR > max_err) max_err = eR;
        }
    }
    CHECK(max_err < 1e-3f);

    osk_body_shutdown();
    osk_pak_unmount_all();
    std::remove(pak_path.c_str());
}

static void test_dragon_breath_art_time() {
    // Fire breath: ramp [0, 0.067], seamless loop [0.067, 1.9336667) = exact 4 UV cycles, release fade [2.0, 2.333]
    const OskArtTime fire = {1.9336667f, 2.0f, 0.333f, 0.067f};
    CHECK(std::fabs(osk_art_eval_time(&fire, 0.03f, -1.f) - 0.03f) < 1e-5f);
    CHECK(std::fabs(osk_art_eval_time(&fire, 1.0f, -1.f) - 1.0f) < 1e-5f);
    // Past 1.0s it must KEEP advancing (never frozen at 1.0s!) and wrap seamlessly every 1.8666667s
    CHECK(std::fabs(osk_art_eval_time(&fire, 1.5f, -1.f) - 1.5f) < 1e-5f);
    CHECK(std::fabs(osk_art_eval_time(&fire, 0.067f + 1.8666667f + 0.5f, -1.f) - (0.067f + 0.5f)) < 1e-4f);
    // On stop: plays release fade from 2.0s onwards
    CHECK(std::fabs(osk_art_eval_time(&fire, 3.0f, 0.15f) - 2.15f) < 1e-5f);
    // Plain clamp without loop_start still clamps at hold
    const OskArtTime plain = {1.0f, 2.0f, 0.333f, 0.f};
    CHECK(std::fabs(osk_art_eval_time(&plain, 5.0f, -1.f) - 1.0f) < 1e-5f);
}

static struct {
    u32 last_ab;
    int last_added;
    int cb_count;
    char last_notice[96];
} g_ab_cb;

static void on_ab_cb(u32 spell, int added) {
    g_ab_cb.last_ab = spell;
    g_ab_cb.last_added = added;
    g_ab_cb.cb_count++;
}

static void on_notice_cb(const char *msg) {
    if (msg) std::snprintf(g_ab_cb.last_notice, sizeof g_ab_cb.last_notice, "%s", msg);
}

static void test_dynamic_abilities_powers_save_and_cost() {
    enum : u32 {
        NPC_PLAYER = 0x00000007u,
        RACE_NORD = 0x00013746u,
        RACE_BRETON = 0x00013741u,
        SPL_FLAMES = 0x00012FCDu,
        SPL_HEALING = 0x00012FCCu,
        SPL_FIREBOLT = 0x00012FD0u,
        SPL_NORD_RESIST_FROST = 0x000AA020u,
        SPL_NORD_BATTLE_CRY = 0x000E40C4u,
        SPL_LORD_STONE = 0x000E5F58u,       // Standing Stone ability (+25% magic resist)
        SPL_WARRIOR_STONE = 0x000E5F4Cu,    // Standing Stone ability (+50 DamageResist AV 39)
        SPL_SHADOW_POWER = 0x000E5F5Du,     // Standing Stone power (equippable in voice slot)
        SPL_LESSER_POWER = 0x000E5F5Eu,     // Lesser power
        SPL_DISEASE_ATAXIA = 0x000B877Eu,   // Disease ability
        SPL_CURE_DISEASE = 0x000EE5C3u,     // Cure Disease spell
        MGEF_FLAMES = 0x00012F03u,
        MGEF_HEALING = 0x00012F04u,
        MGEF_FIREBOLT = 0x00012F05u,
        MGEF_RESIST_FROST = 0x00012F0Au,
        MGEF_RESIST_MAG = 0x00012F0Bu,
        MGEF_ARMOR_BONUS = 0x00012F0Du,
        MGEF_BATTLE_CRY = 0x00012F0Cu,
        MGEF_INVIS = 0x00012F0Eu,
        MGEF_DISEASE = 0x00012F0Fu,
        MGEF_CURE_DISEASE = 0x00012F10u,
    };

    Bytes mgefs = group(
        label_tag("MGEF"), 0,
        cat({mgef_rec(MGEF_FLAMES, "FireDamageConcAimed", "Fire Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
                      1.5f, 20, 41, OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED),
             mgef_rec(MGEF_HEALING, "RestoreHealthConcSelf", "Restore Health", 0, 1.2f, 22, -1,
                      OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_FIREBOLT, "FireDamageFFAimed", "Fire Damage", OSK_MGEF_F_HOSTILE | OSK_MGEF_F_DETRIMENTAL,
                      1.5f, 20, 41, OSK_MGEF_ARCH_VALUE_MOD, 24, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED),
             mgef_rec(MGEF_RESIST_FROST, "AbResistFrost", "Resist Frost", 0, 0.f, -1, -1,
                      OSK_MGEF_ARCH_VALUE_MOD, 43, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_RESIST_MAG, "AbResistMagic", "Resist Magic", 0, 0.f, -1, -1,
                      OSK_MGEF_ARCH_VALUE_MOD, 44, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_ARMOR_BONUS, "AbDamageResist", "Armor Bonus", 0, 0.f, -1, -1,
                      OSK_MGEF_ARCH_VALUE_MOD, 39, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_BATTLE_CRY, "NordBattleCry", "Battle Cry", OSK_MGEF_F_HOSTILE, 0.f, -1, -1,
                      OSK_MGEF_ARCH_DEMORALIZE, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_INVIS, "InvisSelf", "Invisibility", 0, 0.f, 21, -1,
                      OSK_MGEF_ARCH_INVISIBILITY, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_DISEASE, "AtaxiaEffect", "Ataxia", OSK_MGEF_F_DETRIMENTAL, 0.f, -1, -1,
                      OSK_MGEF_ARCH_VALUE_MOD, 13, OSK_CAST_CONSTANT, OSK_DELIVERY_SELF),
             mgef_rec(MGEF_CURE_DISEASE, "CureDiseaseSelf", "Cure Disease", 0, 0.f, 22, -1,
                      OSK_MGEF_ARCH_CURE_DISEASE, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF)}));

    Bytes spels = group(
        label_tag("SPEL"), 0,
        cat({spel_rec(SPL_FLAMES, "Flames", "Flames", 14, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_FLAMES, 8.f, 0),
             spel_rec(SPL_HEALING, "Healing", "Healing", 12, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF,
                      OSK_EQUP_EITHER_HAND, MGEF_HEALING, 10.f, 0),
             spel_rec(SPL_FIREBOLT, "Firebolt", "Firebolt", 40, OSK_SPEL_SPELL, 0.f, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED,
                      OSK_EQUP_EITHER_HAND, MGEF_FIREBOLT, 25.f, 0),
             spel_rec(SPL_NORD_RESIST_FROST, "AbNordResistFrost", "Resist Frost", 0, OSK_SPEL_ABILITY, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_RESIST_FROST, 50.f, 0),
             spel_rec(SPL_NORD_BATTLE_CRY, "RaceNordBattleCry", "Battle Cry", 0, OSK_SPEL_POWER, 0.f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_VOICE, MGEF_BATTLE_CRY, 99.f, 30),
             spel_rec(SPL_LORD_STONE, "doomLordAbility", "The Lord Stone", 0, OSK_SPEL_ABILITY, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_RESIST_MAG, 25.f, 0),
             spel_rec(SPL_WARRIOR_STONE, "doomWarriorAbility", "The Warrior Stone", 0, OSK_SPEL_ABILITY, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_ARMOR_BONUS, 50.f, 0),
             spel_rec(SPL_SHADOW_POWER, "doomShadowPower", "The Shadow Stone", 0, OSK_SPEL_POWER, 0.f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_VOICE, MGEF_INVIS, 1.f, 60),
             spel_rec(SPL_LESSER_POWER, "LesserPowerTest", "Night Eye", 0, OSK_SPEL_LESSER_POWER, 0.f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_VOICE, MGEF_INVIS, 1.f, 30),
             spel_rec(SPL_DISEASE_ATAXIA, "DiseaseAtaxia", "Ataxia", 0, OSK_SPEL_DISEASE, 0.f, OSK_CAST_CONSTANT,
                      OSK_DELIVERY_SELF, 0, MGEF_DISEASE, 25.f, 0),
             spel_rec(SPL_CURE_DISEASE, "CureDiseaseSpell", "Cure Disease", 10, OSK_SPEL_SPELL, 0.f, OSK_CAST_FIRE_AND_FORGET,
                      OSK_DELIVERY_SELF, OSK_EQUP_EITHER_HAND, MGEF_CURE_DISEASE, 1.f, 0)}));

    Bytes npcs = group(label_tag("NPC_"), 0, npc_rec(NPC_PLAYER, "Player", RACE_NORD, {SPL_FLAMES, SPL_HEALING}));
    Bytes races = group(label_tag("RACE"), 0,
                        cat({race_rec(RACE_NORD, "NordRace", "Nord", {SPL_NORD_BATTLE_CRY, SPL_NORD_RESIST_FROST}),
                             race_rec(RACE_BRETON, "BretonRace", "Breton", {})}));

    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), mgefs, spels, npcs, races});
    std::string pak_path = tmp_path("abilities_powers.osk");

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("magic_ap.esm", plugin, &err));
    CHECK(lo.build(&err));
    rec::Options ropt{};
    rec::Result rres;
    CHECK(rec::convert_records(lo, nullptr, ropt, rres, &err));

    PakWriter pw;
    CHECK(pw.open(pak_path));
    for (const auto &p : rres.payloads) pw.add(p.key, p.type, p.bytes.data(), p.bytes.size());
    CHECK(pw.finish());

    osk_pak_unmount_all();
    OskPak *pak = osk_pak_mount(pak_path.c_str());
    CHECK(pak != nullptr);

    OskActorValues av{};
    av.base[OSK_AV_HEALTH] = av.cur[OSK_AV_HEALTH] = 100.f;
    av.base[OSK_AV_MAGICKA] = av.cur[OSK_AV_MAGICKA] = 100.f;
    av.base[OSK_AV_STAMINA] = av.cur[OSK_AV_STAMINA] = 100.f;

    std::memset(&g_ab_cb, 0, sizeof g_ab_cb);
    AppMagicInit mi{};
    mi.player_av = &av;
    mi.player_race = RACE_NORD;
    mi.on_ability_changed = on_ab_cb;
    mi.on_notice = on_notice_cb;
    app_magic_init(&mi);

    const OskUiMagic *ui = osk_app_ui_magic();
    OskUiSpell list[64];

    // 1. Dynamic Ability learning (Standing Stones) -> deduplicated, recomputes passive resist & AV bonus, fires callback
    CHECK(app_magic_has_ability(SPL_NORD_RESIST_FROST) == 1);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 0);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 0.f, 1e-3f);

    CHECK(app_magic_learn(SPL_LORD_STONE) == 1);
    CHECK(app_magic_learn(SPL_LORD_STONE) == 0); // deduplicated
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 1);
    CHECK(g_ab_cb.cb_count == 1 && g_ab_cb.last_ab == SPL_LORD_STONE && g_ab_cb.last_added == 1);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 25.f, 1e-3f);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_FROST], 50.f, 1e-3f);

    CHECK(app_magic_learn(SPL_WARRIOR_STONE) == 1);
    CHECK_NEAR(app_magic_av_bonus(0, 39), 50.f, 1e-3f);
    u32 abs[32];
    u32 ab_n = app_magic_abilities(abs, 32);
    CHECK(ab_n == 3);

    // Dynamic abilities survive race swap!
    app_magic_set_race(RACE_BRETON);
    CHECK(app_magic_has_ability(SPL_NORD_RESIST_FROST) == 0);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 1);
    CHECK(app_magic_has_ability(SPL_WARRIOR_STONE) == 1);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 25.f, 1e-3f);
    app_magic_set_race(RACE_NORD);
    CHECK(app_magic_has_ability(SPL_NORD_RESIST_FROST) == 1);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 1);

    // 2. Dynamic Power & Lesser Power learning + voice-slot equip + unlearn unequip
    CHECK(app_magic_learn(SPL_SHADOW_POWER) == 1);
    CHECK(app_magic_learn(SPL_SHADOW_POWER) == 0); // deduplicated
    CHECK(app_magic_learn(SPL_LESSER_POWER) == 1);
    CHECK(app_magic_has_power(SPL_SHADOW_POWER) == 1);
    CHECK(app_magic_has_power(SPL_LESSER_POWER) == 1);
    ui->select(SPL_SHADOW_POWER, 0); // equip power into voice slot
    CHECK(app_magic_state()->shout != nullptr && app_magic_state()->shout->form_id == SPL_SHADOW_POWER);

    u32 n = ui->list(list, 64);
    CHECK(has_ui_spell(list, n, SPL_LORD_STONE, OSK_UI_ACTIVE));
    CHECK(has_ui_spell(list, n, SPL_WARRIOR_STONE, OSK_UI_ACTIVE));
    CHECK(has_ui_spell(list, n, SPL_SHADOW_POWER, OSK_UI_POWER));
    CHECK(has_ui_spell(list, n, SPL_LESSER_POWER, OSK_UI_POWER));

    // 3. Save / Load persistence (ABLP + MAGC chunks)
    static u8 save_buf[64 * 1024];
    OskSaveWriter w;
    osk_save_writer_init(&w, save_buf, sizeof save_buf);
    app_magic_save(&w);
    OskSaveMeta meta{};
    meta.label = "Test";
    u32 save_sz = osk_save_finish(&w, &meta);
    CHECK(save_sz > 0);

    // Wipe via new_game, confirm dynamic abilities & powers are gone
    app_magic_new_game(RACE_NORD);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 0);
    CHECK(app_magic_has_ability(SPL_WARRIOR_STONE) == 0);
    CHECK(app_magic_has_power(SPL_SHADOW_POWER) == 0);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 0.f, 1e-3f);

    // Load save -> dynamic abilities, powers, resistances, AND equipped power in voice slot are restored!
    OskSaveImage img{};
    CHECK(osk_save_parse(save_buf, save_sz, &img) == OSK_OK);
    app_magic_load(&img);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 1);
    CHECK(app_magic_has_ability(SPL_WARRIOR_STONE) == 1);
    CHECK(app_magic_has_power(SPL_SHADOW_POWER) == 1);
    CHECK(app_magic_has_power(SPL_LESSER_POWER) == 1);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 25.f, 1e-3f);
    CHECK_NEAR(app_magic_av_bonus(0, 39), 50.f, 1e-3f);
    CHECK(app_magic_state()->shout != nullptr && app_magic_state()->shout->form_id == SPL_SHADOW_POWER);

    // Unlearn dynamic ability -> removes it, recomputes resist, notifies callback
    CHECK(app_magic_unlearn(SPL_LORD_STONE) == 1);
    CHECK(app_magic_has_ability(SPL_LORD_STONE) == 0);
    CHECK_NEAR(app_magic_player_resist()[OSK_MAGIC_RES_MAGIC], 0.f, 1e-3f);
    CHECK(g_ab_cb.last_ab == SPL_LORD_STONE && g_ab_cb.last_added == 0);

    // Unlearn equipped dynamic power -> unequips voice slot cleanly
    CHECK(app_magic_unlearn(SPL_SHADOW_POWER) == 1);
    CHECK(app_magic_has_power(SPL_SHADOW_POWER) == 0);
    CHECK(app_magic_state()->shout == nullptr || app_magic_state()->shout->form_id != SPL_SHADOW_POWER);

    // 4. Fortify <School> cost reduction (displayed in spell_list() AND live casting magicka consumption)
    CHECK(app_magic_learn(SPL_FIREBOLT) == 1);
    ui->select(SPL_FIREBOLT, 0); // equip Firebolt in right hand

    auto find_cost = [&](u32 form) -> f32 {
        u32 cnt = ui->list(list, 64);
        for (u32 i = 0; i < cnt; i++)
            if (list[i].form == form && list[i].kind == OSK_UI_SPELL) return list[i].cost;
        return -1.f;
    };

    const f32 cost_0 = find_cost(SPL_FIREBOLT);
    CHECK(cost_0 > 20.f);

    // Push 50% Fortify Destruction via AppMagicFrame (index 2 = Destruction)
    AppMagicFrame mf{};
    mf.dt = 1.f / 60.f;
    mf.controllable = 1;
    mf.ready = 1;
    mf.fwd[1] = 1.f;
    mf.right[0] = 1.f;
    mf.school_cost_pct[2] = 50.f;
    app_magic_pre_body(&mf);

    const f32 cost_50 = find_cost(SPL_FIREBOLT);
    CHECK_NEAR(cost_50, cost_0 * 0.5f, 0.25f);

    // Cast Firebolt at 50% Fortify Destruction: drains ~cost_50 magicka (NOT cost_0!)
    OskGameSettings gs{};
    osk_game_settings_defaults(&gs);
    av.cur[OSK_AV_MAGICKA] = 100.f;
    OskInput in_press{}, in_rel{};
    in_press.buttons = gs.btn_attack;
    in_press.pressed = gs.btn_attack;
    app_magic_filter_input(&in_press, &gs, mf.dt, 1, 0);
    app_magic_pre_body(&mf); // enters CHARGING -> READY (charge_time == 0)
    for (int k = 0; k < 30; k++) { // releases Firebolt; it leaves at MRh_Release's SpellFire_Event (0.167 s)
        app_magic_filter_input(&in_rel, &gs, mf.dt, 1, 0);
        app_magic_pre_body(&mf);
    }
    const f32 drained_50 = 100.f - av.cur[OSK_AV_MAGICKA];
    CHECK_NEAR(drained_50, cost_50, 0.5f);

    // Push 120% Fortify Destruction (capped at 100% -> 0 cost free casting!)
    mf.school_cost_pct[2] = 120.f;
    for (int k = 0; k < 20; k++) { // let RELEASE recovery (0.22s) finish
        app_magic_filter_input(&in_rel, &gs, mf.dt, 1, 0);
        app_magic_pre_body(&mf);
    }
    CHECK_NEAR(find_cost(SPL_FIREBOLT), 0.f, 1e-4f);

    av.cur[OSK_AV_MAGICKA] = 100.f;
    in_press.buttons = gs.btn_attack;
    in_press.pressed = gs.btn_attack;
    app_magic_filter_input(&in_press, &gs, mf.dt, 1, 0);
    app_magic_pre_body(&mf);
    app_magic_filter_input(&in_rel, &gs, mf.dt, 1, 0);
    app_magic_pre_body(&mf);
    CHECK_NEAR(av.cur[OSK_AV_MAGICKA], 100.f, 1e-3f); // 0 magicka consumed!

    // 5. Disease + Cure Disease special effect
    CHECK(app_magic_learn(SPL_DISEASE_ATAXIA) == 1);
    CHECK(app_magic_has_ability(SPL_DISEASE_ATAXIA) == 1);
    CHECK(app_magic_learn(SPL_CURE_DISEASE) == 1);
    ui->select(SPL_CURE_DISEASE, 0);
    for (int k = 0; k < 20; k++) {
        app_magic_filter_input(&in_rel, &gs, mf.dt, 1, 0);
        app_magic_pre_body(&mf);
    }
    in_press.buttons = gs.btn_attack;
    in_press.pressed = gs.btn_attack;
    app_magic_filter_input(&in_press, &gs, mf.dt, 1, 0);
    app_magic_pre_body(&mf);
    for (int k = 0; k < 30; k++) { // a self spell leaves at MRh_SelfRelease's SpellFire_Event (0.367 s)
        app_magic_filter_input(&in_rel, &gs, mf.dt, 1, 0);
        app_magic_pre_body(&mf);
    }
    CHECK(app_magic_has_ability(SPL_DISEASE_ATAXIA) == 0);
    CHECK(std::strcmp(g_ab_cb.last_notice, "All diseases cured.") == 0);

    app_magic_shutdown();
    osk_pak_unmount_all();
    std::remove(pak_path.c_str());
}

// ---------------- Part 5: issue #16: no shout before a word of it is unlocked ----------------
static u32 g_words[4]; // per WOOP 0xA01..0xA03: bit 0 learned, bit 1 unlocked
static int t_unlocked(const u32 w[3]) {
    int n = 0;
    while (n < 3 && w[n] >= 0xA01 && w[n] <= 0xA03 && (g_words[w[n] - 0xA01] & 2u)) n++;
    return n;
}
static int t_learned(const u32 w[3]) {
    for (int i = 0; i < 3; i++)
        if (w[i] >= 0xA01 && w[i] <= 0xA03 && g_words[w[i] - 0xA01]) return 1;
    return 0;
}
static int t_unlock_next(u32, const u32 w[3]) { // a dragon soul
    for (int i = 0; i < 3; i++)
        if (w[i] >= 0xA01 && w[i] <= 0xA03 && g_words[w[i] - 0xA01] == 1u) return g_words[w[i] - 0xA01] = 3u, 1;
    return 0;
}

static struct { u32 n, shout, words_then; } g_word_ev;
static void t_word_unlocked(u32 shout) {
    g_word_ev.n++;
    g_word_ev.shout = shout;
    g_word_ev.words_then = (u32)t_unlocked((const u32[3]){0xA01u, 0xA02u, 0xA03u});
}

static void test_shouts_are_learned_first() {
    enum : u32 { RACE_NORD = 0x00013746u, SHO_FORCE = 0x00013E07u, SHO_OTHER = 0x00070000u, POWER = 0x000E40C4u, MGEF = 0x900u };
    Bytes mgefs = group(label_tag("MGEF"), 0, mgef_rec(MGEF, "Push", "Push", OSK_MGEF_F_HOSTILE, 0.f, -1, -1, OSK_MGEF_ARCH_VALUE_MOD,
                                                      24, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED));
    Bytes sp = spel_rec(POWER, "Cry", "Battle Cry", 0, OSK_SPEL_POWER, 0.f, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF,
                        OSK_EQUP_VOICE, MGEF, 1.f, 1);
    Bytes woops, snam, snam2;
    for (u32 k = 0; k < 3; k++) {
        sp = cat({sp, spel_rec(0xB01 + k, "Force", "Force", 0, OSK_SPEL_SPELL, 0.f, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_AIMED,
                               OSK_EQUP_VOICE, MGEF, 1.f, 1)});
        woops = cat({woops, record("WOOP", 0, 0xA01 + k, sub("FULL", zs("Fus"))), record("WOOP", 0, 0xA11 + k, sub("FULL", zs("Yol")))});
        snam = cat({snam, sub("SNAM", cat({pod(0xA01u + k), pod(0xB01u + k), pod(15.f + 15.f * (f32)k)}))});
        snam2 = cat({snam2, sub("SNAM", cat({pod(0xA11u + k), pod(0xB01u + k), pod(10.f)}))});
    }
    Bytes shou = cat({record("SHOU", 0, SHO_FORCE, cat({sub("FULL", zs("Unrelenting Force")), snam})),
                      record("SHOU", 0, SHO_OTHER, cat({sub("FULL", zs("Other")), snam2}))});
    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), mgefs, group(label_tag("SPEL"), 0, sp), group(label_tag("WOOP"), 0, woops),
                        group(label_tag("SHOU"), 0, shou), group(label_tag("NPC_"), 0, npc_rec(7, "Player", RACE_NORD, {})),
                        group(label_tag("RACE"), 0, race_rec(RACE_NORD, "NordRace", "Nord", {}))});
    std::string pak_path = tmp_path("shouts.osk"), err;
    esm::LoadOrder lo;
    CHECK(lo.add_bytes("shouts.esm", plugin, &err) && lo.build(&err));
    rec::Result rres;
    CHECK(rec::convert_records(lo, nullptr, rec::Options{}, rres, &err));
    PakWriter pw;
    CHECK(pw.open(pak_path));
    for (const auto &p : rres.payloads) pw.add(p.key, p.type, p.bytes.data(), p.bytes.size());
    CHECK(pw.finish());
    osk_pak_unmount_all();
    CHECK(osk_pak_mount(pak_path.c_str()) != nullptr);

    OskActorValues av{};
    for (int k = 0; k < 3; k++) av.base[k] = av.cur[k] = 100.f;
    AppMagicInit mi{};
    mi.player_av = &av;
    mi.player_race = RACE_NORD;
    const OskUiMagic *ui = osk_app_ui_magic();
    OskUiSpell list[32];
    auto words = [&](u32 form) { // -1 not in the menu
        const u32 n = ui->list(list, 32);
        for (u32 i = 0; i < n; i++)
            if (list[i].form == form && list[i].kind == OSK_UI_SHOUT) return (int)list[i].words;
        return -1;
    };
    AppMagicFrame mf{};
    mf.dt = 1.f / 30.f, mf.controllable = 1, mf.ready = 1;
    mf.fwd[1] = 1.f, mf.right[0] = 1.f;
    OskGameSettings gs;
    osk_game_settings_defaults(&gs);
    auto shout_for = [&](int frames) { // the shout button held, then let go; how many shouts left the voice slot
        const u32 n0 = app_magic_state()->shouts;
        for (int k = 0; k < frames + 5; k++) {
            OskInput in{};
            if (k < frames) in.buttons = gs.btn_shout, in.pressed = k ? 0 : gs.btn_shout;
            app_magic_filter_input(&in, &gs, mf.dt, 1, 0);
            app_magic_pre_body(&mf);
        }
        return app_magic_state()->shouts - n0;
    };

    // no quest data at all (no callback): nothing, not all three words
    app_magic_init(&mi);
    CHECK(words(SHO_FORCE) == -1 && app_magic_state()->shout == nullptr);
    ui->select(SHO_FORCE, 0);
    CHECK(app_magic_state()->shout == nullptr && shout_for(40) == 0);
    app_magic_shutdown();

    mi.shout_words = t_unlocked, mi.shout_learned = t_learned, mi.unlock_shout = t_unlock_next;
    mi.on_word_unlocked = t_word_unlocked;
    g_word_ev = {};
    app_magic_init(&mi);
    // the starting loadout and a new game (Helgen)
    for (int pass = 0; pass < 2; pass++) {
        CHECK(app_magic_state()->shout == nullptr && words(SHO_FORCE) == -1 && words(SHO_OTHER) == -1);
        ui->select(SHO_FORCE, 0); // a favourite, the console
        CHECK(app_magic_state()->shout == nullptr && shout_for(40) == 0);
        app_magic_new_game(RACE_NORD);
    }
    // a word wall taught the first word: listed with 0 words (greyed out), still no shout
    CHECK(ui->unlock_shout(SHO_FORCE) == 0 && g_word_ev.n == 0); // no word learned: nothing to unlock, no New Voice Power
    g_words[0] = 1;
    CHECK(words(SHO_FORCE) == 0 && words(SHO_OTHER) == -1);
    ui->select(SHO_FORCE, 0);
    CHECK(app_magic_state()->shout == nullptr && shout_for(40) == 0);
    // Dragon Rising / a soul unlocks it: one word, however long the button is held
    CHECK(ui->unlock_shout(SHO_FORCE) == 1 && words(SHO_FORCE) == 1);
    CHECK(g_word_ev.n == 1 && g_word_ev.shout == SHO_FORCE && g_word_ev.words_then == 1); // the word is usable when it is told
    CHECK(ui->unlock_shout(SHO_FORCE) == 0 && ui->unlock_shout(SHO_OTHER) == 0 && ui->unlock_shout(0x1234u) == 0);
    CHECK(g_word_ev.n == 1);
    ui->select(SHO_FORCE, 0);
    CHECK(app_magic_state()->shout && app_magic_state()->shout->form_id == SHO_FORCE && app_magic_state()->words_known == 1);
    CHECK(shout_for(90) == 1 && app_magic_state()->shout_level_last == 1);
    // the second and third word reach the equipped shout
    g_words[1] = 1;
    CHECK(ui->unlock_shout(SHO_FORCE) == 1);
    CHECK(words(SHO_FORCE) == 2 && app_magic_state()->words_known == 2);
    CHECK(g_word_ev.n == 2 && g_word_ev.words_then == 2);
    g_words[2] = 3; // Game.UnlockWord: picked up within 30 frames
    for (int k = 0; k < 31; k++) app_magic_pre_body(&mf);
    CHECK(words(SHO_FORCE) == 3 && app_magic_state()->words_known == 3);

    // saved and loaded; a save made with a shout nobody had taught (before this fix) loads with an empty voice slot
    static u8 buf[64 * 1024];
    OskSaveWriter w;
    osk_save_writer_init(&w, buf, sizeof buf);
    app_magic_save(&w);
    OskSaveMeta meta{};
    meta.label = "Test";
    const u32 sz = osk_save_finish(&w, &meta);
    OskSaveImage img{};
    CHECK(sz > 0 && osk_save_parse(buf, sz, &img) == OSK_OK);
    app_magic_new_game(RACE_NORD);
    app_magic_load(&img);
    CHECK(app_magic_state()->shout && app_magic_state()->shout->form_id == SHO_FORCE && app_magic_state()->words_known == 3);
    std::memset(g_words, 0, sizeof g_words);
    app_magic_load(&img);
    CHECK(app_magic_state()->shout == nullptr && words(SHO_FORCE) == -1);

    // a power in the slot that is lost leaves the slot empty, it does not bring Unrelenting Force
    CHECK(app_magic_learn(POWER) == 1);
    ui->select(POWER, 0);
    CHECK(app_magic_state()->shout && app_magic_state()->shout->form_id == POWER);
    CHECK(app_magic_unlearn(POWER) == 1 && app_magic_state()->shout == nullptr);

    app_magic_shutdown();
    osk_pak_unmount_all();
    std::remove(pak_path.c_str());
}

// ---------------- Part 6: ActiveMagicEffect: what the quests hear of an effect and for how long ----------------
struct FxNote { u32 ref, spell, mgef, caster; f32 dur, mag; };
static std::vector<FxNote> g_fx;
static void t_effect_ex(u32 ref, u32 spell, u32 mgef, u32 caster, f32 dur, f32 mag) { g_fx.push_back({ref, spell, mgef, caster, dur, mag}); }
static std::vector<FxNote> g_fx_old;
static void t_effect_old(u32 ref, u32 spell, u32 mgef) { g_fx_old.push_back({ref, spell, mgef, 0, 0.f, 0.f}); }

static bool mount_plugin(const char *name, const Bytes &plugin, std::string &pak_path) {
    esm::LoadOrder lo;
    std::string err;
    rec::Result rres;
    PakWriter pw;
    pak_path = tmp_path(name);
    if (!lo.add_bytes("fixture.esm", plugin, &err) || !lo.build(&err)) return false;
    if (!rec::convert_records(lo, nullptr, rec::Options{}, rres, &err) || !pw.open(pak_path)) return false;
    for (const auto &p : rres.payloads) pw.add(p.key, p.type, p.bytes.data(), p.bytes.size());
    if (!pw.finish()) return false;
    osk_pak_unmount_all();
    return osk_pak_mount(pak_path.c_str()) != nullptr;
}

static void test_script_effects() {
    enum : u32 { RACE_NORD = 0x00013746u, MG_SCRIPT = 0x901u, MG_ARMOR = 0x902u, MG_HOLD = 0x903u,
                 SP_SCRIPT = 0xC01u, SP_ARMOR = 0xC02u, SP_HOLD = 0xC03u };
    const Bytes mgefs = cat({mgef_rec(MG_SCRIPT, "ScriptFF", "Script", 0, 0.f, -1, -1, OSK_MGEF_ARCH_SCRIPT, -1, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF),
                             mgef_rec(MG_ARMOR, "ArmorFF", "Armor", 0, 0.f, -1, -1, OSK_MGEF_ARCH_VALUE_MOD, 39, OSK_CAST_FIRE_AND_FORGET, OSK_DELIVERY_SELF),
                             mgef_rec(MG_HOLD, "ScriptConc", "Held", 0, 0.f, -1, -1, OSK_MGEF_ARCH_SCRIPT, -1, OSK_CAST_CONCENTRATION, OSK_DELIVERY_SELF)});
    const Bytes spels = cat({spel_rec(SP_SCRIPT, "ScriptSpell", "Script Spell", 5, OSK_SPEL_SPELL, 0.f, OSK_CAST_FIRE_AND_FORGET,
                                      OSK_DELIVERY_SELF, OSK_EQUP_EITHER_HAND, MG_SCRIPT, 7.f, 25),
                             spel_rec(SP_ARMOR, "ArmorSpell", "Armor Spell", 5, OSK_SPEL_SPELL, 0.f, OSK_CAST_FIRE_AND_FORGET,
                                      OSK_DELIVERY_SELF, OSK_EQUP_EITHER_HAND, MG_ARMOR, 40.f, 60),
                             spel_rec(SP_HOLD, "HeldSpell", "Held Spell", 1, OSK_SPEL_SPELL, 0.f, OSK_CAST_CONCENTRATION,
                                      OSK_DELIVERY_SELF, OSK_EQUP_EITHER_HAND, MG_HOLD, 3.f, 1)});
    std::string pak;
    CHECK(mount_plugin("fx.osk", cat({tes4(esm::REC_MASTER, {}), group(label_tag("MGEF"), 0, mgefs), group(label_tag("SPEL"), 0, spels),
                                      group(label_tag("NPC_"), 0, npc_rec(7, "Player", RACE_NORD, {})),
                                      group(label_tag("RACE"), 0, race_rec(RACE_NORD, "NordRace", "Nord", {}))}), pak));
    OskActorValues av{};
    for (int k = 0; k < 3; k++) av.base[k] = av.cur[k] = 500.f;
    AppMagicInit mi{};
    mi.player_av = &av;
    mi.player_race = RACE_NORD;
    mi.on_effect = t_effect_old;
    mi.on_effect_ex = t_effect_ex;
    app_magic_init(&mi);
    AppMagicFrame mf{};
    mf.dt = 1.f / 30.f, mf.controllable = 1, mf.ready = 1, mf.eye_height = 120.f;
    mf.fwd[1] = 1.f, mf.right[0] = 1.f;
    OskGameSettings gs;
    osk_game_settings_defaults(&gs);
    auto cast = [&](u32 spell, int hold) { // into the right hand, the button held for so many frames
        CHECK(app_magic_learn(spell) == 1);
        osk_app_ui_magic()->select(spell, 0);
        for (int k = 0; k < 30; k++) app_magic_pre_body(&mf);
        g_fx.clear();
        g_fx_old.clear();
        for (int k = 0; k < hold + 20; k++) {
            OskInput in{};
            if (k < hold) in.buttons = gs.btn_attack, in.pressed = k ? 0 : gs.btn_attack;
            app_magic_filter_input(&in, &gs, mf.dt, 1, 0);
            app_magic_pre_body(&mf);
        }
        CHECK(app_magic_unlearn(spell) == 1);
    };
    cast(SP_SCRIPT, 40);
    CHECK(g_fx.size() == 1); // started once, not doubled by the module's own event
    if (!g_fx.empty()) {
        CHECK(g_fx[0].ref == 0x14u && g_fx[0].caster == 0x14u && g_fx[0].spell == SP_SCRIPT && g_fx[0].mgef == MG_SCRIPT);
        CHECK(std::fabs(g_fx[0].dur - 25.f) < .01f && std::fabs(g_fx[0].mag - 7.f) < .01f); // its OnEffectFinish is due in 25 s
    }
    CHECK(g_fx_old.empty());
    cast(SP_ARMOR, 40); // any other archetype: at once, with the spell's numbers
    CHECK(g_fx.size() == 1);
    if (!g_fx.empty()) CHECK(g_fx[0].mgef == MG_ARMOR && std::fabs(g_fx[0].dur - 60.f) < .01f && std::fabs(g_fx[0].mag - 40.f) < .01f);
    cast(SP_HOLD, 90); // held for three seconds: the script runs once, not once a frame
    CHECK(g_fx.size() >= 1 && g_fx.size() <= 4);
    for (const FxNote &n : g_fx) CHECK(n.mgef == MG_HOLD && n.ref == 0x14u);

    // a script's spell: there at once, nothing told (its caller does that); dispelled by name, or all
    auto frames = [&](int n) { for (int k = 0; k < n; k++) app_magic_pre_body(&mf); };
    CHECK(app_magic_dispel(0x14u, 0) >= 1);
    frames(2);
    CHECK(!app_magic_actor_has_spell(0x14u, SP_ARMOR) && app_magic_dispel(0x14u, 0) == 0);
    g_fx.clear();
    CHECK(app_magic_script_cast(0x14u, SP_ARMOR, 0x14u, nullptr) == 1 && app_magic_actor_has_spell(0x14u, SP_ARMOR) && g_fx.empty());
    CHECK(app_magic_script_cast(0x14u, 0xDEAD, 0x14u, nullptr) == 0);
    CHECK(app_magic_dispel(0x14u, SP_HOLD) == 0 && app_magic_dispel(0x1234u, SP_ARMOR) == 0);
    frames(2);
    CHECK(app_magic_actor_has_spell(0x14u, SP_ARMOR)); // another spell, another actor
    CHECK(app_magic_dispel(0x14u, SP_ARMOR) == 1);
    frames(2);
    CHECK(!app_magic_actor_has_spell(0x14u, SP_ARMOR));
    // into a hand and out again
    CHECK(app_magic_hold(0xDEAD, OSK_APP_HAND_LEFT, 1) == 0 && app_magic_hold(SP_ARMOR, 3, 1) == 0);
    CHECK(app_magic_learn(SP_ARMOR) == 1 && app_magic_learn(SP_SCRIPT) == 1);
    auto held = [&](u32 spell) { // as the menu shows it
        OskUiSpell l[32];
        const u32 n = osk_app_ui_magic()->list(l, 32);
        for (u32 i = 0; i < n; i++) if (l[i].form == spell) return l[i].equip != 0;
        return false;
    };
    CHECK(app_magic_hold(SP_ARMOR, OSK_APP_HAND_LEFT, 1) == 1 && app_magic_hold(SP_SCRIPT, OSK_APP_HAND_RIGHT, 1) == 1);
    CHECK(held(SP_ARMOR) && held(SP_SCRIPT));
    CHECK(app_magic_hold(SP_SCRIPT, OSK_APP_HAND_LEFT, 0) == 1 && held(SP_ARMOR)); // not what that hand holds
    CHECK(app_magic_hold(SP_ARMOR, OSK_APP_HAND_LEFT, 0) == 1 && !held(SP_ARMOR) && held(SP_SCRIPT));
    CHECK(app_magic_hold(0, OSK_APP_HAND_RIGHT, 0) == 1 && !held(SP_SCRIPT));
    app_magic_set_voice_recovery(12.f);
    CHECK(app_magic_state()->shout_cooldown == 12.f);
    app_magic_set_voice_recovery(-1.f);
    CHECK(app_magic_state()->shout_cooldown == 0.f);
    app_magic_shutdown();

    mi.on_effect_ex = nullptr; // an app with only the old callback still hears of both kinds
    app_magic_init(&mi);
    cast(SP_SCRIPT, 40);
    CHECK(g_fx.empty() && g_fx_old.size() == 1 && g_fx_old[0].mgef == MG_SCRIPT);
    app_magic_shutdown();
    osk_pak_unmount_all();
    std::remove(pak.c_str());
}

// ---------------- Part 7: app_skills reads its numbers from the game settings ----------------
static void test_skill_game_settings() {
    // every setting gets a value of its own, so one that is read into the wrong place (or not at all) shows
    static const char *const names[] = {
        "fSkillUseCurve", "fXPLevelUpBase", "fXPLevelUpMult", "fXPPerSkillRank", "fSkillUsageLockPickVeryEasy", "fSkillUsageLockPickEasy",
        "fSkillUsageLockPickAverage", "fSkillUsageLockPickHard", "fSkillUsageLockPickVeryHard", "fSkillUsageLockPickBroken",
        "fSneakAttackSkillUsageMelee", "fSneakAttackSkillUsageRanged", "fSkillUsageSneakPerSecond", "fTemperingSkillUseMult",
        "fDisenchantSkillUse", "fSkillUsageRechargeMult", "fIntimidateConfidenceMultCowardly", "fIntimidateConfidenceMultCautious",
        "fIntimidateConfidenceMultAverage", "fIntimidateConfidenceMultBrave", "fIntimidateConfidenceMultFoolhardy",
        "fIntimidateSpeechcraftCurve", "fBribeScale", "fBribeNPCLevelMult", "fBribeSpeechcraftMult", "fBribeCostCurve"};
    const u32 n = (u32)(sizeof names / sizeof names[0]);
    auto expect = [&](const f32 *want) {
        const OskPlayerSkills *s = app_skills();
        const OskSkillUsage *u = app_skills_usage();
        const OskSpeechGmst *sp = app_skills_speech_gmst();
        const f32 got[] = {s->g.use_curve, s->g.level_up_base, s->g.level_up_mult, s->g.xp_per_rank, u->lockpick[0], u->lockpick[1],
                           u->lockpick[2], u->lockpick[3], u->lockpick[4], u->lockpick_broken, u->sneak_attack, u->sneak_attack_ranged,
                           u->sneak_per_second, u->tempering_mult, u->disenchant, u->recharge_mult, sp->intimidate_conf[0],
                           sp->intimidate_conf[1], sp->intimidate_conf[2], sp->intimidate_conf[3], sp->intimidate_conf[4],
                           sp->intimidate_curve, sp->bribe_scale, sp->bribe_npc_level, sp->bribe_speech, sp->bribe_curve};
        CHECK(sizeof got / sizeof got[0] == n);
        for (u32 i = 0; i < n; i++) {
            if (std::fabs(got[i] - want[i]) > 1e-4f) std::fprintf(stderr, "  %s: %g, expected %g\n", names[i], (double)got[i], (double)want[i]);
            CHECK(std::fabs(got[i] - want[i]) <= 1e-4f);
        }
    };
    // without the records: Skyrim.esm's and TESV.exe's values
    osk_pak_unmount_all();
    app_skills_init(0x00013746u, nullptr);
    const OskSkillUsage *u = app_skills_usage();
    CHECK(app_skills() && app_skills()->g.use_curve == 1.95f && app_skills()->g.level_up_base == 75.f);
    CHECK(app_skills()->g.level_up_mult == 25.f && app_skills()->g.xp_per_rank == 1.f);
    CHECK(u->lockpick[0] == 2.f && u->lockpick[1] == 3.f && u->lockpick[2] == 5.f && u->lockpick[3] == 8.f && u->lockpick[4] == 13.f);
    CHECK(u->lockpick_broken == 0.25f);
    // a better lock and a broken pick teach what their settings say
    auto learned = [](int opened, u32 level) {
        const int k = 14 - OSK_AV_FIRST_SKILL; // Lockpicking; a level too far away to come in between
        OskPlayerSkills *s = app_skills();
        app_skills_new_game();
        s->curve[k].use_mult = 1.f, s->curve[k].use_offset = 0.f, s->curve[k].improve_offset = 1e6f;
        app_skills_lockpick(opened, level);
        return s->xp[k];
    };
    const f32 base[5] = {learned(1, 1), learned(1, 25), learned(1, 50), learned(1, 75), learned(1, 100)}, broke = learned(0, 50);
    CHECK(base[0] == 2.f && base[1] == 3.f && base[2] == 5.f && base[3] == 8.f && base[4] == 13.f && broke == 0.25f);
    app_skills_shutdown();

    Bytes gmst;
    std::vector<f32> want(n);
    for (u32 i = 0; i < n; i++) {
        want[i] = 1.25f + 0.5f * (f32)i;
        gmst = cat({gmst, record("GMST", 0, 0xD00u + i, cat({sub("EDID", zs(names[i])), sub("DATA", pod(want[i]))}))});
    }
    std::string pak;
    CHECK(mount_plugin("skills.osk", cat({tes4(esm::REC_MASTER, {}), group(label_tag("GMST"), 0, gmst),
                                          group(label_tag("RACE"), 0, race_rec(0x00013746u, "NordRace", "Nord", {}))}), pak));
    app_skills_init(0x00013746u, nullptr);
    expect(want.data());
    CHECK(std::fabs(app_skills_sneak_rate() - want[12]) < 1e-4f);
    static const u32 lv[5] = {1, 25, 50, 75, 100}; // and the XP follows
    for (int t = 0; t < 5; t++) CHECK(std::fabs(learned(1, lv[t]) - want[4 + t]) < 1e-3f);
    CHECK(std::fabs(learned(0, 50) - want[9]) < 1e-3f);
    app_skills_shutdown();
    osk_pak_unmount_all();
    std::remove(pak.c_str());
}

int main() {
    static u8 frame_buf[512 * 1024];
    osk_frame_init(frame_buf, sizeof frame_buf);
    test_starting_spells_and_race_swap();
    test_fp_magic_hands_and_turning();
    test_3p_sprint_pose();
    test_tail_gait_change();
    test_real_skyrim_1p_magic_clips();
    test_dragon_breath_art_time();
    test_dynamic_abilities_powers_save_and_cost();
    test_shouts_are_learned_first();
    test_script_effects();
    test_skill_game_settings();
    std::printf("test_magic_hands: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
