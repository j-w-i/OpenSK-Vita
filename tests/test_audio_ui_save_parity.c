/* Comprehensive Skyrim LE parity test suite (Agent 5):
 *   1. Audio: ASPC/REVB 14-param I3DL2 multi-tap reverb + CPU microbenchmark, MUSC priority stack,
 *      MUST LNAM mid-track loop cue points, SNCT hierarchy, SOPM reverb send, WATR SNAM proximity,
 *      interior portal occlusion, speech highlight attenuation.
 *   2. UI/SWF/RaceMenu: Developer console (all Skyrim LE commands + prid + ring buffer),
 *      QuantityMenu slider, GiftMenu, CreditsMenu, TutorialMenu, Controls remapping + conflict swap
 *      + settings.oss persistence, Staff Enchanter, Persuade/Intimidate/Bribe speech checks,
 *      RaceMenu Facial Hair + tint compositing + Vampire/Werewolf + RaceSexCamera + IME fallback,
 *      SWF vector drawing API + MorphShape interpolation.
 *   3. Runtime Skyrim.ini / SkyrimPrefs.ini zero-alloc parser.
 *   4. Save System Parity: 64 manual + 1 quick + 3 rotating autosaves (autosave1..3.oss),
 *      osk_save_request_autosave triggers & toggles & menu timer, OSK_SAVE_CHUNK_THUMB (128x72 RGB565),
 *      optional PHYS/WSTA/XDAT chunks, and 100% backwards compatibility with legacy saves. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <osk/soundscape.h>
#include <osk/utf8.h>
#include "audio/audio.h"
#include "audio/room.h"
#include "audio/soundscape.h"
#include "chargen/chargen.h"
#include "core/profile.h"
#include "game/settings.h"
#include "inventory/inventory.h"
#include "platform/thread.h"
#include "save/save.h"
#include "swf/swf.h"
#include "swf/swf_int.h"
#include "ui/racemenu.h"
#include "ui/ui.h"
#include "ui/ui_console.h"
#include "ui/ui_swf_craft.h"
#include "ui/ui_swf_int.h"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        g_checks++;                                                                         \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            g_fails++;                                                                      \
        }                                                                                   \
    } while (0)

#define CHECK_NEAR(a, b, eps) CHECK(fabsf((f32)(a) - (f32)(b)) <= (eps))

/* ============================================================================
 * 1. AUDIO: ASPC/REVB I3DL2, CPU BENCHMARK, MUSC STACK, LNAM, SNCT, WATER
 * ============================================================================ */

/* Reference copy of the legacy 3-modulo comb reverb inner loop (for CPU cost comparison). */
static void legacy_comb_reverb_bench(s16 *stereo, u32 frames, s32 *sum_out) {
    static s16 bufL[2048], bufR[2048];
    static u32 idxL = 0, idxR = 0;
    const u32 lenL = 1487, lenR = 1667;
    s32 lpL = 0, lpR = 0, acc = 0;
    for (u32 i = 0; i < frames; i++) {
        s32 inL = stereo[i * 2], inR = stereo[i * 2 + 1];
        s32 dL = bufL[idxL], dR = bufR[idxR];
        lpL = (lpL * 128 + dL * 128) >> 8;
        lpR = (lpR * 128 + dR * 128) >> 8;
        s32 wL = inL + ((lpL * 160) >> 8);
        s32 wR = inR + ((lpR * 160) >> 8);
        if (wL > 32767) wL = 32767; else if (wL < -32768) wL = -32768;
        if (wR > 32767) wR = 32767; else if (wR < -32768) wR = -32768;
        bufL[idxL] = (s16)wL;
        bufR[idxR] = (s16)wR;
        idxL = (idxL + 1u) % lenL;
        idxR = (idxR + 1u) % lenR;
        s32 outL = inL + ((dL * 100) >> 8);
        s32 outR = inR + ((dR * 100) >> 8);
        stereo[i * 2] = (s16)(outL > 32767 ? 32767 : outL < -32768 ? -32768 : outL);
        stereo[i * 2 + 1] = (s16)(outR > 32767 ? 32767 : outR < -32768 ? -32768 : outR);
        acc += stereo[i * 2] + stereo[i * 2 + 1];
    }
    *sum_out = acc;
}

static void test_reverb_i3dl2_and_bench(void) {
    OskAudioConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.memory_bytes = 2 * 1024 * 1024;
    cfg.threaded = 0;
    CHECK(osk_audio_init(&cfg) == OSK_OK);

    /* Skyrim.esm IntCaveLarge REVB parameters */
    OskSscReverb cave;
    memset(&cave, 0, sizeof cave);
    cave.form_id = 0x000E3243u;
    cave.decay_ms = 3200;
    cave.hf_ref_hz = 5000;
    cave.room_filter_db = -6;
    cave.room_hf_filter_db = -12;
    cave.reflections_db = -8;
    cave.reverb_amp_db = 2;
    cave.decay_hf_ratio_pct = 55;
    cave.reflect_delay_ms = 24;
    cave.reverb_delay_ms = 42;
    cave.diffusion_pct = 90;
    cave.density_pct = 85;

    OskAudioReverb r;
    osk_audio_reverb_from_ssc(&cave, &r);
    CHECK_NEAR(r.wet, 0.6310f * osk_room_tail(3.2f), 0.005f); /* -6 + 2 dB */
    CHECK_NEAR(r.decay, 3.2f, 0.001f);
    CHECK_NEAR(r.damping, 1.0f - 0.2512f, 0.001f); /* -12 dB */
    CHECK_NEAR(r.hf_decay, 0.55f, 0.001f);
    CHECK_NEAR(r.early_wet, 0.1995f, 0.001f); /* -6 - 8 dB */
    CHECK_NEAR(r.early_delay_ms, 24.0f, 1.0f);
    CHECK_NEAR(r.delay_ms, 66.0f, 0.01f); /* the tail counts from the first reflection */
    CHECK_NEAR(r.diffusion, 0.90f, 0.01f);
    CHECK_NEAR(r.density, 0.85f, 0.01f);

    /* Dry room yields low wet mix */
    OskSscReverb dry;
    memset(&dry, 0, sizeof dry);
    dry.form_id = 0x1111u;
    dry.decay_ms = 200;
    dry.room_filter_db = -100;
    dry.reverb_amp_db = -100;
    dry.reflections_db = -100;
    OskAudioReverb rdry;
    osk_audio_reverb_from_ssc(&dry, &rdry);
    CHECK(rdry.wet < 0.02f);

    /* Apply reverb with smooth crossfade and verify render output + zero-div CPU cost */
    osk_audio_set_reverb_transition_time(0.25f);
    osk_audio_set_reverb_ssc(&cave, 0.25f);
    OskAudioReverb cur;
    osk_audio_get_reverb(&cur);
    CHECK_NEAR(cur.wet, r.wet, 0.01f);

    /* Microbenchmark: 48,000 stereo frames (1s @ 48 kHz) of upgraded mixer+reverb vs legacy comb loop */
    enum { NFRAMES = 256, ITERS = 188 }; /* 48,128 frames */
    s16 buf_new[NFRAMES * 2];
    s16 buf_old[NFRAMES * 2];
    for (u32 i = 0; i < NFRAMES * 2; i++) buf_old[i] = (s16)((i * 131) & 1023);

    /* Warmup */
    osk_audio_render(buf_new, NFRAMES);
    s32 dummy = 0;
    legacy_comb_reverb_bench(buf_old, NFRAMES, &dummy);

    u64 t0 = osk_time_us();
    for (int it = 0; it < ITERS; it++) osk_audio_render(buf_new, NFRAMES);
    u64 us_new = osk_time_us() - t0;

    u64 t1 = osk_time_us();
    u32 sum_old = 0; /* only keeps the work from being optimised away: may wrap */
    for (int it = 0; it < ITERS; it++) {
        s32 s = 0;
        legacy_comb_reverb_bench(buf_old, NFRAMES, &s);
        sum_old += (u32)s;
    }
    u64 us_old = osk_time_us() - t1;
    (void)sum_old;

    printf("[bench] reverb 1s@48kHz: upgraded mixer+reverb = %llu us, legacy 3-mod comb = %llu us\n",
           (unsigned long long)us_new, (unsigned long long)us_old);
    /* Upgraded full mixer + multi-tap reverb must stay well under real-time budget (< 50 ms for 1 s of audio)
     * and competitive with the legacy comb loop (zero integer divisions in inner loop). */
    CHECK(us_new < 50000u);
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define NO_TIMING 1 /* it slows the two loops by different amounts */
#endif
#endif
#ifndef NO_TIMING
    CHECK(us_new <= us_old * 3u + 1500u);
#endif

    osk_audio_shutdown();
}

/* Helper to append aligned bytes into a dynamic test buffer */
typedef struct TestBuf {
    u8 *data;
    u32 size;
    u32 cap;
} TestBuf;

static u32 tb_align8(TestBuf *b) {
    u32 pad = (8u - (b->size & 7u)) & 7u;
    if (b->size + pad > b->cap) {
        b->cap = (b->cap ? b->cap * 2u : 4096u) + pad;
        b->data = (u8 *)realloc(b->data, b->cap);
    }
    memset(b->data + b->size, 0, pad);
    b->size += pad;
    return b->size;
}

static u32 tb_push(TestBuf *b, const void *src, u32 n) {
    u32 off = b->size;
    if (b->size + n > b->cap) {
        while (b->cap < b->size + n) b->cap = b->cap ? b->cap * 2u : 4096u;
        b->data = (u8 *)realloc(b->data, b->cap);
    }
    if (n && src) memcpy(b->data + off, src, n);
    b->size += n;
    return off;
}

static void test_soundscape_musc_aspc_water_and_snct(void) {
    OskAudioConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.memory_bytes = 2 * 1024 * 1024;
    cfg.threaded = 0;
    CHECK(osk_audio_init(&cfg) == OSK_OK);

    /* Build a valid OSSC v1 + OSX1 extended soundscape table in memory */
    TestBuf tb = {0};
    OskSscHeader hdr;
    memset(&hdr, 0, sizeof hdr);
    hdr.magic = OSK_SSC_MAGIC;
    hdr.version = OSK_SSC_VERSION;
    hdr.header_size = (u16)sizeof(OskSscHeader);
    tb_push(&tb, &hdr, sizeof hdr);

    /* 6 tracks (1 per music type), sorted by form_id */
    OskSscTrack tracks[6];
    memset(tracks, 0, sizeof tracks);
    for (u32 i = 0; i < 6; i++) {
        tracks[i].form_id = 0x1000u + i;
        tracks[i].type = OSK_SSC_TRK_SINGLE;
        tracks[i].hour_mask = OSK_SSC_ALL_HOURS;
        tracks[i].duration = 12.0f;
        tracks[i].key = 0xABC0000000000001ull + i;
        snprintf(tracks[i].name, sizeof tracks[i].name, "MUSTrack0%u", i + 1);
    }
    u32 track_off = tb_align8(&tb);
    tb_push(&tb, tracks, sizeof tracks);

    u32 trk_idx[6] = {0, 1, 2, 3, 4, 5};
    u32 trk_idx_off = tb_align8(&tb);
    tb_push(&tb, trk_idx, sizeof trk_idx);

    /* 6 music types with Skyrim LE priorities (lower number = higher priority), sorted by form_id */
    OskSscMusicType mtypes[6];
    memset(mtypes, 0, sizeof mtypes);
    static const char *const names[6] = {
        "MUSExplore", "MUSCombat", "MUSCombatBoss", "MUSCombatDragon", "MUSCombatCivilWar", "MUSSpecialQuest"
    };
    static const u8 kinds[6] = {
        OSK_SSC_MUS_EXPLORE, OSK_SSC_MUS_COMBAT, OSK_SSC_MUS_COMBAT,
        OSK_SSC_MUS_COMBAT, OSK_SSC_MUS_COMBAT, OSK_SSC_MUS_OTHER
    };
    static const u16 prios[6] = {50, 35, 25, 20, 30, 10};
    for (u32 i = 0; i < 6; i++) {
        mtypes[i].form_id = 0x2000u + i;
        mtypes[i].priority = prios[i];
        mtypes[i].fade = 1.0f;
        mtypes[i].first_track = i;
        mtypes[i].track_count = 1;
        mtypes[i].kind = kinds[i];
        snprintf(mtypes[i].name, sizeof mtypes[i].name, "%s", names[i]);
    }
    u32 mtype_off = tb_align8(&tb);
    tb_push(&tb, mtypes, sizeof mtypes);

    /* 1 interior cell (0x5000) with default explore music (index 0) */
    OskSscCell cell;
    memset(&cell, 0, sizeof cell);
    cell.form_id = 0x5000u;
    cell.world = 0;       /* interior */
    cell.music_type = 0;  /* MUSExplore index */
    u32 cell_off = tb_align8(&tb);
    tb_push(&tb, &cell, sizeof cell);

    /* First verify v1 legacy table (no OSX1 extension) is valid! */
    hdr.sec[OSK_SSC_SEC_MUSIC_TYPES] = (OskSscSection){mtype_off, 6};
    hdr.sec[OSK_SSC_SEC_TRACKS]      = (OskSscSection){track_off, 6};
    hdr.sec[OSK_SSC_SEC_REFS]        = (OskSscSection){trk_idx_off, 6};
    hdr.sec[OSK_SSC_SEC_CELLS]       = (OskSscSection){cell_off, 1};
    memcpy(tb.data, &hdr, sizeof hdr);
    CHECK(osk_soundscape_table_valid(tb.data, tb.size) == 1);
    CHECK(osk_ssc_ext_header(tb.data, tb.size) == NULL);

    /* Now append OSX1 extension block with REVB, ASPC, CELL_ACOUSTIC, WATR, LNAM, SNCT, SOPM, SNDR_LINK */
    u32 ext_off = tb_align8(&tb);
    OskSscExtHeader ext;
    memset(&ext, 0, sizeof ext);
    ext.magic = OSK_SSC_EXT_MAGIC;
    ext.version = OSK_SSC_EXT_VERSION;
    ext.header_size = (u16)sizeof(OskSscExtHeader);
    tb_push(&tb, &ext, sizeof ext);

    OskSscReverb revb;
    memset(&revb, 0, sizeof revb);
    revb.form_id = 0x6001u;
    revb.decay_ms = 2400;
    revb.hf_ref_hz = 5000;
    revb.room_filter_db = -5;
    revb.room_hf_filter_db = -8;
    revb.reflections_db = -6;
    revb.reverb_amp_db = 0;
    revb.decay_hf_ratio_pct = 60;
    revb.reflect_delay_ms = 18;
    revb.reverb_delay_ms = 36;
    revb.diffusion_pct = 85;
    revb.density_pct = 80;
    snprintf(revb.name, sizeof revb.name, "IntCaveLarge");
    ext.sec[OSK_SSC_EXT_REVERBS] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &revb, sizeof revb);

    OskSscAcousticSpace aspc;
    memset(&aspc, 0, sizeof aspc);
    aspc.form_id = 0x6101u;
    aspc.ambient_sound = 0x7001u;
    aspc.region_override = 0;
    aspc.reverb_index = 0;
    ext.sec[OSK_SSC_EXT_ACOUSTIC_SPACES] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &aspc, sizeof aspc);

    OskSscCellAcoustic ca;
    memset(&ca, 0, sizeof ca);
    ca.cell_form_id = 0x5000u;
    ca.acoustic_space_index = 0;
    ca.water_form_id = 0x6201u;
    ca.flags = 1u;
    ext.sec[OSK_SSC_EXT_CELL_ACOUSTICS] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &ca, sizeof ca);

    OskSscWaterSound ws;
    memset(&ws, 0, sizeof ws);
    ws.water_form_id = 0x6201u;
    ws.ambient_sound = 0x7002u;
    ext.sec[OSK_SSC_EXT_WATER_SOUNDS] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &ws, sizeof ws);

    OskSscTrackLoop tl;
    memset(&tl, 0, sizeof tl);
    tl.track_index = 0;
    tl.loop_begin_sec = 0.25f;
    tl.loop_end_sec = 4.50f;
    tl.loop_count = 2;
    ext.sec[OSK_SSC_EXT_TRACK_LOOPS] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &tl, sizeof tl);

    /* SNCT 3-level hierarchy: Master (0x8000, vol=1.0) -> SFX (0x8001, vol=0.8) -> Footsteps (0x8002, vol=0.5) */
    OskSscSoundCategory sncts[3];
    memset(sncts, 0, sizeof sncts);
    sncts[0].form_id = 0x8000u; sncts[0].parent_form_id = 0;       sncts[0].static_vol_u16 = 65535u;
    sncts[1].form_id = 0x8001u; sncts[1].parent_form_id = 0x8000u; sncts[1].static_vol_u16 = 52428u; /* ~0.8 */
    sncts[2].form_id = 0x8002u; sncts[2].parent_form_id = 0x8001u; sncts[2].static_vol_u16 = 32768u; /* ~0.5 */
    ext.sec[OSK_SSC_EXT_SNCT] = (OskSscSection){tb_align8(&tb), 3};
    tb_push(&tb, sncts, sizeof sncts);

    OskSscSoundOutput sopm;
    memset(&sopm, 0, sizeof sopm);
    sopm.form_id = 0x8100u;
    sopm.reverb_send_pct = 45;
    sopm.mnam_type = 1;
    ext.sec[OSK_SSC_EXT_SOPM] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &sopm, sizeof sopm);

    OskSscSndrLink slink;
    memset(&slink, 0, sizeof slink);
    slink.sndr_form_id = 0x8200u;
    slink.snct_index = 2;
    slink.sopm_index = 0;
    ext.sec[OSK_SSC_EXT_SNDR_LINKS] = (OskSscSection){tb_align8(&tb), 1};
    tb_push(&tb, &slink, sizeof slink);

    u32 ext_size = tb.size - ext_off;
    memcpy(tb.data + ext_off, &ext, sizeof ext);
    hdr.reserved[0] = ext_off;
    hdr.reserved[1] = OSK_SSC_EXT_MAGIC;
    hdr.reserved[2] = ext_size;
    memcpy(tb.data, &hdr, sizeof hdr);

    CHECK(osk_soundscape_table_valid(tb.data, tb.size) == 1);
    CHECK(osk_ssc_ext_header(tb.data, tb.size) != NULL);
    CHECK(osk_soundscape_init_table(tb.data, tb.size) == OSK_OK);

    /* Verify SNCT hierarchy loaded automatically into audio module */
    CHECK_NEAR(osk_audio_snct_effective_volume(0x8000u), 1.0f, 0.001f);
    CHECK_NEAR(osk_audio_snct_effective_volume(0x8001u), 0.8f, 0.001f);
    CHECK_NEAR(osk_audio_snct_effective_volume(0x8002u), 0.4f, 0.001f);
    osk_audio_set_snct_duck(0x8001u, 0.5f);
    CHECK_NEAR(osk_audio_snct_effective_volume(0x8002u), 0.2f, 0.001f);
    osk_audio_set_snct_duck(0x8001u, 1.0f);

    /* Exercise MUSC priority stack */
    OskAudioListener lis;
    memset(&lis, 0, sizeof lis);
    lis.forward[1] = 1.0f; lis.up[2] = 1.0f;

    OskSoundscapeInput in;
    memset(&in, 0, sizeof in);
    in.dt = 0.05f;
    in.listener = &lis;
    in.world_form_id = 0;
    in.interior_cell = 0x5000u;
    in.hour = 12.0f;

    OskSoundscapeStats st;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(st.enabled == 1);
    CHECK(strcmp(st.music_type, "MUSExplore") == 0);

    /* Active cell ASPC+REVB should have applied our cave reverb */
    OskAudioReverb cur_rev;
    osk_audio_get_reverb(&cur_rev);
    CHECK(cur_rev.wet > 0.10f);
    CHECK_NEAR(cur_rev.delay_ms, 54.0f, 0.01f);

    /* Combat variants via MUSC stack */
    in.in_combat = 1;
    in.combat_music_kind = OSK_COMBAT_MUS_NORMAL;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSCombat") == 0);

    in.combat_music_kind = OSK_COMBAT_MUS_BOSS;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSCombatBoss") == 0);

    in.combat_music_kind = OSK_COMBAT_MUS_DRAGON;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSCombatDragon") == 0);

    in.combat_music_kind = OSK_COMBAT_MUS_CIVILWAR;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSCombatCivilWar") == 0);

    /* Scripted push (priority 10 beats Dragon priority 20) & pop */
    osk_soundscape_music_push(0x2005u); /* MUSSpecialQuest */
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSSpecialQuest") == 0);

    osk_soundscape_music_pop(0x2005u);
    in.in_combat = 0;
    in.combat_music_kind = OSK_COMBAT_MUS_NONE;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(strcmp(st.music_type, "MUSExplore") == 0);

    /* Multi-point water ambient proximity driver */
    OskWaterAudioPoint wpts[2] = {
        {{100.0f, 0.0f, 0.0f}, 1024.0f, 0x6201u},
        {{9000.0f, 0.0f, 0.0f}, 1024.0f, 0x6201u},
    };
    osk_soundscape_set_water_points(wpts, 2);
    osk_soundscape_update(&in);
    osk_soundscape_set_water_points(NULL, 0);

    /* Interior room-portal occlusion helper */
    osk_audio_clear_portal_occlusions();
    f32 ppos[3] = {50.0f, 0.0f, 0.0f};
    f32 lpos[3] = {0.0f, 0.0f, 0.0f};
    f32 epos_behind[3] = {100.0f, 0.0f, 0.0f};
    f32 epos_side[3]   = {0.0f, 200.0f, 0.0f};
    osk_audio_set_portal_occlusion(1, ppos, 20.0f, 0.75f);
    CHECK_NEAR(osk_audio_eval_portal_occlusion(lpos, epos_behind), 0.75f, 0.01f);
    CHECK_NEAR(osk_audio_eval_portal_occlusion(lpos, epos_side), 0.0f, 0.01f);
    osk_audio_clear_portal_occlusions();
    CHECK_NEAR(osk_audio_eval_portal_occlusion(lpos, epos_behind), 0.0f, 0.01f);

    /* Speech highlight attenuation & Doppler scale */
    osk_audio_set_speech_atten(-6.0f, 0.5f);
    osk_audio_set_highlight_voice(0);
    osk_audio_set_doppler_scale(1.0f);

    /* Issue #19: from a room with its own REVB (fully faded in) straight into one without, and back: each gets its own */
    s16 pcm[2 * 512];
    for (int i = 0; i < 60; i++) { osk_soundscape_update(&in); osk_audio_render(pcm, 512); } /* 3.0 s */
    osk_soundscape_get_stats(&st);
    CHECK_NEAR(st.reverb_fade, 1.0f, 1e-4f);
    osk_audio_get_reverb(&cur_rev);
    CHECK_NEAR(cur_rev.delay_ms, 54.0f, 0.01f);
    in.interior_cell = 0x5001u; /* no acoustic space */
    osk_soundscape_update(&in);
    osk_audio_get_reverb(&cur_rev);
    CHECK(cur_rev.wet == 0.0f && cur_rev.early_wet == 0.0f); /* none, like Skyrim's default room */
    in.interior_cell = 0x5000u;
    osk_soundscape_update(&in);
    osk_audio_get_reverb(&cur_rev);
    CHECK_NEAR(cur_rev.delay_ms, 54.0f, 0.01f);

    osk_soundscape_shutdown();
    osk_audio_shutdown();
    free(tb.data);
}

/* ============================================================================
 * 2. DEVELOPER CONSOLE, MENUS, CONTROLS REMAP, RACEMENU & SWF VM
 * ============================================================================ */

typedef struct ConsoleSpy {
    char last_coc[64];
    u32 last_item_target, last_item_form;
    s32 last_item_count;
    u32 last_spell_form, last_perk_form;
    s32 last_level;
    char last_skill[32];
    f32 last_skill_amt;
    int last_av_op;
    char last_av_name[32];
    f32 last_av_val;
    char last_quest[32];
    s32 last_stage;
    int racemenu_opened;
    u32 moveto_src, moveto_dst;
    u32 killed_ref, resurrected_ref;
    f32 scale_val;
    int tmm_show, tmm_disc, tmm_ft;
    int lock_state, lock_level;
    int enabled_state;
    f32 fov_world, fov_first;
    char last_global[32];
    f32 last_global_val;
    char last_save[32], last_load[32];
    int quit_called;
} ConsoleSpy;

static int spy_coc(void *u, const char *cell) {
    ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_coc, sizeof s->last_coc, "%s", cell); return 1;
}
static int spy_add_item(void *u, u32 tgt, u32 form, s32 cnt) {
    ConsoleSpy *s = (ConsoleSpy *)u; s->last_item_target = tgt; s->last_item_form = form; s->last_item_count = cnt; return 1;
}
static int spy_add_spell(void *u, u32 tgt, u32 form) {
    (void)tgt; ((ConsoleSpy *)u)->last_spell_form = form; return 1;
}
static int spy_add_perk(void *u, u32 tgt, u32 form) {
    (void)tgt; ((ConsoleSpy *)u)->last_perk_form = form; return 1;
}
static int spy_set_level(void *u, u32 tgt, s32 lv) {
    (void)tgt; ((ConsoleSpy *)u)->last_level = lv; return 1;
}
static int spy_adv_skill(void *u, const char *sk, f32 amt) {
    ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_skill, sizeof s->last_skill, "%s", sk); s->last_skill_amt = amt; return 1;
}
static int spy_av(void *u, u32 tgt, int op, const char *av, f32 val, f32 *out) {
    (void)tgt; ConsoleSpy *s = (ConsoleSpy *)u;
    s->last_av_op = op; snprintf(s->last_av_name, sizeof s->last_av_name, "%s", av);
    if (op == 0 && out) *out = s->last_av_val;
    else s->last_av_val = (op == 2) ? s->last_av_val + val : val;
    return 1;
}
static int spy_set_stage(void *u, const char *q, s32 st) {
    ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_quest, sizeof s->last_quest, "%s", q); s->last_stage = st; return 1;
}
static int spy_get_stage(void *u, const char *q, s32 *out) {
    ConsoleSpy *s = (ConsoleSpy *)u; (void)q; *out = s->last_stage; return 1;
}
static int spy_sqt(void *u, char *buf, u32 cap) {
    (void)u; snprintf(buf, cap, "Current quest: MQ101"); return 1;
}
static int spy_complete_quest(void *u, const char *q) {
    ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_quest, sizeof s->last_quest, "%s", q); s->last_stage = 999; return 1;
}
static int spy_racemenu(void *u) { ((ConsoleSpy *)u)->racemenu_opened++; return 1; }
static int spy_moveto(void *u, u32 m, u32 d) { ConsoleSpy *s = (ConsoleSpy *)u; s->moveto_src = m; s->moveto_dst = d; return 1; }
static int spy_kill(void *u, u32 r) { ((ConsoleSpy *)u)->killed_ref = r; return 1; }
static int spy_resurrect(void *u, u32 r) { ((ConsoleSpy *)u)->resurrected_ref = r; return 1; }
static int spy_set_scale(void *u, u32 r, f32 sc) { (void)r; ((ConsoleSpy *)u)->scale_val = sc; return 1; }
static int spy_get_scale(void *u, u32 r, f32 *out) { (void)r; *out = ((ConsoleSpy *)u)->scale_val; return 1; }
static int spy_tmm(void *u, int sh, int di, int ft) { ConsoleSpy *s = (ConsoleSpy *)u; s->tmm_show = sh; s->tmm_disc = di; s->tmm_ft = ft; return 1; }
static int spy_lock(void *u, u32 r, int lk, s32 lv) { (void)r; ConsoleSpy *s = (ConsoleSpy *)u; s->lock_state = lk; s->lock_level = lv; return 1; }
static int spy_enabled(void *u, u32 r, int en) { (void)r; ((ConsoleSpy *)u)->enabled_state = en; return 1; }
static int spy_fov(void *u, f32 w, f32 fp) { ConsoleSpy *s = (ConsoleSpy *)u; s->fov_world = w; s->fov_first = fp; return 1; }
static int spy_global(void *u, const char *g, f32 v) { ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_global, sizeof s->last_global, "%s", g); s->last_global_val = v; return 1; }
static int spy_save(void *u, const char *n) { ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_save, sizeof s->last_save, "%s", n); return 1; }
static int spy_load(void *u, const char *n) { ConsoleSpy *s = (ConsoleSpy *)u; snprintf(s->last_load, sizeof s->last_load, "%s", n); return 1; }
static int spy_quit(void *u) { ((ConsoleSpy *)u)->quit_called = 1; return 1; }

static void test_developer_console(void) {
    osk_console_init();
    ConsoleSpy spy;
    memset(&spy, 0, sizeof spy);
    spy.scale_val = 1.0f;

    OskConsoleCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.user = &spy;
    cb.coc = spy_coc;
    cb.add_item = spy_add_item;
    cb.add_spell = spy_add_spell;
    cb.add_perk = spy_add_perk;
    cb.set_level = spy_set_level;
    cb.adv_skill = spy_adv_skill;
    cb.actor_value = spy_av;
    cb.set_stage = spy_set_stage;
    cb.get_stage = spy_get_stage;
    cb.sqt = spy_sqt;
    cb.complete_quest = spy_complete_quest;
    cb.show_race_menu = spy_racemenu;
    cb.move_to = spy_moveto;
    cb.kill = spy_kill;
    cb.resurrect = spy_resurrect;
    cb.set_scale = spy_set_scale;
    cb.get_scale = spy_get_scale;
    cb.tmm = spy_tmm;
    cb.set_lock = spy_lock;
    cb.set_enabled = spy_enabled;
    cb.set_fov = spy_fov;
    cb.set_global = spy_global;
    cb.save_game = spy_save;
    cb.load_game = spy_load;
    cb.quit_game = spy_quit;
    osk_console_set_callbacks(&cb);

    CHECK(!osk_console_is_open());
    osk_console_toggle();
    CHECK(osk_console_is_open());

    CHECK(osk_console_exec("coc Riverwood") == 1);
    CHECK(strcmp(spy.last_coc, "Riverwood") == 0);

    CHECK(osk_console_exec("tgm") == 1 && osk_console_flag("tgm") == 1);
    CHECK(osk_console_exec("tcl") == 1 && osk_console_flag("tcl") == 1);
    CHECK(osk_console_exec("tfc") == 1 && osk_console_flag("tfc") == 1);
    CHECK(osk_console_exec("tai") == 1 && osk_console_flag("tai") == 1);
    CHECK(osk_console_exec("tcai") == 1 && osk_console_flag("tcai") == 1);
    CHECK(osk_console_exec("tgm") == 1 && osk_console_flag("tgm") == 0);

    CHECK(osk_console_exec("player.additem 0000000f 500") == 1);
    CHECK(spy.last_item_target == 0x14u && spy.last_item_form == 0xFu && spy.last_item_count == 500);
    CHECK(osk_console_exec("player.removeitem 0000000f 50") == 1);
    CHECK(spy.last_item_count == -50);
    CHECK(osk_console_exec("player.addspell 00012fcd") == 1 && spy.last_spell_form == 0x12FCDu);
    CHECK(osk_console_exec("player.addperk 000babed") == 1 && spy.last_perk_form == 0xBABEDu);
    CHECK(osk_console_exec("player.setlevel 25") == 1 && spy.last_level == 25);
    CHECK(osk_console_exec("advskill destruction 1000") == 1 && strcmp(spy.last_skill, "destruction") == 0);

    CHECK(osk_console_exec("player.setav health 350") == 1 && spy.last_av_op == 1 && spy.last_av_val == 350.0f);
    CHECK(osk_console_exec("player.modav health 50") == 1 && spy.last_av_op == 2 && spy.last_av_val == 400.0f);
    CHECK(osk_console_exec("player.forceav health 500") == 1 && spy.last_av_op == 3 && spy.last_av_val == 500.0f);
    CHECK(osk_console_exec("player.getav health") == 1 && spy.last_av_op == 0);

    CHECK(osk_console_exec("setstage MQ101 50") == 1 && strcmp(spy.last_quest, "MQ101") == 0 && spy.last_stage == 50);
    CHECK(osk_console_exec("getstage MQ101") == 1);
    CHECK(osk_console_exec("sqt") == 1);
    CHECK(osk_console_exec("completequest MQ101") == 1 && spy.last_stage == 999);
    CHECK(osk_console_exec("showracemenu") == 1 && spy.racemenu_opened == 1);

    /* Target selection via prid */
    CHECK(osk_console_exec("prid 0001a695") == 1 && osk_console_target() == 0x1A695u);
    CHECK(osk_console_exec("moveto 14") == 1 && spy.moveto_src == 0x1A695u && spy.moveto_dst == 0x14u);
    CHECK(osk_console_exec("kill") == 1 && spy.killed_ref == 0x1A695u);
    CHECK(osk_console_exec("resurrect") == 1 && spy.resurrected_ref == 0x1A695u);
    CHECK(osk_console_exec("setscale 1.25") == 1);
    CHECK_NEAR(spy.scale_val, 1.25f, 0.001f);
    CHECK(osk_console_exec("getscale") == 1);
    CHECK(osk_console_exec("tmm 1 0 1") == 1 && spy.tmm_show == 1 && spy.tmm_disc == 0 && spy.tmm_ft == 1);
    CHECK(osk_console_exec("lock 75") == 1 && spy.lock_state == 1 && spy.lock_level == 75);
    CHECK(osk_console_exec("unlock") == 1 && spy.lock_state == 0);
    CHECK(osk_console_exec("disable") == 1 && spy.enabled_state == 0);
    CHECK(osk_console_exec("enable") == 1 && spy.enabled_state == 1);
    CHECK(osk_console_exec("fov 80 70") == 1 && spy.fov_world == 80.0f && spy.fov_first == 70.0f);
    CHECK(osk_console_exec("set timescale to 12") == 1 && strcmp(spy.last_global, "timescale") == 0 && spy.last_global_val == 12.0f);
    CHECK(osk_console_exec("set MyVar to 42.5") == 1 && strcmp(spy.last_global, "MyVar") == 0);
    CHECK_NEAR(spy.last_global_val, 42.5f, 0.001f);
    CHECK(osk_console_exec("help") == 1);
    CHECK(osk_console_exec("save mysave") == 1 && strcmp(spy.last_save, "mysave") == 0);
    CHECK(osk_console_exec("load mysave") == 1 && strcmp(spy.last_load, "mysave") == 0);
    CHECK(osk_console_exec("qqq") == 1 && spy.quit_called == 1);

    CHECK(osk_console_log_count() > 10);
    CHECK(osk_console_log_line(0) != NULL);
    osk_console_open(0);
    CHECK(!osk_console_is_open());
}

/* Every command, by its short and its long name, reaches the same callback with the same arguments. */
typedef struct CmdNote { char cmd[24], arg[3][32]; u32 ref; int argc, calls, answer; const char *say; } CmdNote;
static int note_command(void *u, const char *cmd, u32 ref, int argc, const char *const argv[], char *out, u32 cap) {
    CmdNote *n = (CmdNote *)u;
    snprintf(n->cmd, sizeof n->cmd, "%s", cmd);
    memset(n->arg, 0, sizeof n->arg);
    for (int i = 0; i < argc && i < 3; i++) snprintf(n->arg[i], sizeof n->arg[i], "%s", argv[i]);
    n->ref = ref, n->argc = argc, n->calls++;
    if (n->say) snprintf(out, cap, "%s", n->say);
    return n->answer;
}
static int note_flag(void *u, const char *flag, int *out) {
    CmdNote *n = (CmdNote *)u;
    (void)out;
    snprintf(n->cmd, sizeof n->cmd, "%s", flag);
    n->calls++;
    return n->answer;
}
static int log_has(const char *text) {
    for (u32 i = 0; i < osk_console_log_count(); i++)
        if (strstr(osk_console_log_line(i), text)) return 1;
    return 0;
}
static void test_console_names(void) {
    static const char *const k_flags[][2] = {
        {"tgm", "ToggleGodMode"}, {"tim", "ToggleImmortalMode"}, {"tcl", "ToggleCollision"}, {"tfc", "ToggleFreeFlyCamera"},
        {"tfc", "ToggleFlyCam"}, {"tai", "ToggleAI"}, {"tcai", "ToggleCombatAI"}, {"tdetect", "ToggleDetection"},
        {"tm", "ToggleMenus"}, {"twf", "ToggleWireframe"}, {"tb", "ToggleBorders"}, {"tg", "ToggleGrass"},
        {"ts", "ToggleSky"}, {"tt", "ToggleTrees"}, {"tws", "ToggleWaterSystem"}, {"tll", "ToggleLODLand"},
    };
    static const struct { const char *shrt, *lng, *args; } k_app[] = {
        {"sqv", "ShowQuestVars", "MQ101"}, {"sqs", "ShowQuestStages", "MQ101"}, {"sgtm", "SetGlobalTimeMultiplier", "0.5"},
        {"sucsm", "SetUFOCamSpeedMult", "4"}, {"psb", "PlayerSpellBook", ""}, {"killall", "KillAllActors", ""},
        {"resetai", "ResetAI", ""}, {"removespell", "RemoveSpellFromActor", "00012FCD"}, {"equipitem", "EquipItem", "00012EB7"}, {"unequipitem", "UnequipItem", "00012EB7"}, {"removeperk", "RemovePerkFromActor", "000BABED"},
        {"addshout", "AddShoutToActor", "00013E07"}, {"startquest", "StartQuest", "MQ102"}, {"stopquest", "StopQuest", "MQ102"},
        {"fw", "ForceWeather", "0010A230"}, {"sw", "SetWeather", "0010A230"}, {"movetoqt", "MoveToQuestTarget", "MQ101"},
        {"sexchange", "SexChange", ""}, {"coe", "CenterOnExterior", "5 -3"}, {"inv", "ShowInventory", ""},
        {"rw", "ReleaseWeatherOverride", ""},
    };
    static const char *const k_same[][2] = {
        {"coc", "CenterOnCell"}, {"qqq", "QuitGame"}, {"tmm", "ToggleMapMarkers"}, {"fov", "SetCameraFOV"}, {"showracemenu", "ShowRaceMenu"},
        {"save", "SaveGame"}, {"load", "LoadGame"}, {"prid", "PickRefByID"}, {"getav", "GetActorValue"}, {"setav", "SetActorValue"},
        {"modav", "ModActorValue"}, {"forceav", "ForceActorValue"}, {"sqt", "ShowQuestTargets"}, {"help", "Help"}, {"setstage", "SetStage"},
        {"getstage", "GetStage"}, {"completequest", "CompleteQuest"}, {"additem", "AddItem"}, {"removeitem", "RemoveItem"},
        {"addspell", "AddSpell"}, {"addperk", "AddPerk"}, {"kill", "Kill"}, {"resurrect", "Resurrect"}, {"lock", "Lock"}, {"unlock", "Unlock"},
        {"enable", "Enable"}, {"disable", "Disable"}, {"setscale", "SetScale"}, {"getscale", "GetScale"}, {"advskill", "AdvancePCSkill"},
    };
    CmdNote n;
    char line[96];
    OskConsoleCallbacks cb;
    memset(&n, 0, sizeof n);
    memset(&cb, 0, sizeof cb);
    cb.user = &n, cb.toggle_flag = note_flag, cb.command = note_command;
    osk_console_init();
    osk_console_set_callbacks(&cb);
    n.answer = 1;
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_flags); i++) {
        CHECK(osk_console_exec(k_flags[i][0]) == 1 && strcmp(n.cmd, k_flags[i][0]) == 0);
        CHECK(osk_console_flag(k_flags[i][0]) == 1 && osk_console_flag(k_flags[i][1]) == 1);
        n.cmd[0] = 0;
        CHECK(osk_console_exec(k_flags[i][1]) == 1 && strcmp(n.cmd, k_flags[i][0]) == 0); /* the long name undoes it */
        CHECK(osk_console_flag(k_flags[i][0]) == 0);
    }
    n.answer = 0; /* what the game cannot do is not shown as on */
    CHECK(osk_console_exec("twf") == 0 && osk_console_flag("twf") == 0 && log_has("twf: not available"));
    n.answer = 1;
    osk_console_set_target(0x1A695u);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_app); i++)
        for (int lng = 0; lng < 2; lng++) {
            memset(n.cmd, 0, sizeof n.cmd);
            snprintf(line, sizeof line, "%s %s", lng ? k_app[i].lng : k_app[i].shrt, k_app[i].args);
            CHECK(osk_console_exec(line) == 1 && strcmp(n.cmd, k_app[i].shrt) == 0 && n.ref == 0x1A695u);
            CHECK(strncmp(k_app[i].args, n.arg[0], strlen(n.arg[0])) == 0 && (n.argc > 0) == (k_app[i].args[0] != 0));
        }
    CHECK(osk_console_exec("coe 5 -3") == 1 && n.argc == 2 && strcmp(n.arg[1], "-3") == 0);
    CHECK(osk_console_exec("PLAYER.psb") == 1 && n.ref == 0x14u);
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_same); i++) {
        CHECK(osk_console_command(k_same[i][1]) != NULL && strcmp(osk_console_command(k_same[i][1]), k_same[i][0]) == 0);
        CHECK(osk_console_command(k_same[i][0]) == osk_console_command(k_same[i][1]));
    }
    /* answers: failed, unknown, several lines */
    n.answer = 0;
    CHECK(osk_console_exec("startquest NoSuchQuest") == 0 && log_has("startquest failed"));
    n.answer = -1;
    CHECK(osk_console_exec("sexchange") == 0 && log_has("sexchange: not available"));
    n.answer = 1, n.say = "first line\nsecond line";
    CHECK(osk_console_exec("sqv MQ101") == 1);
    CHECK(strcmp(osk_console_log_line(0), "second line") == 0 && strcmp(osk_console_log_line(1), "first line") == 0);
    /* arguments missing or wrong, no callback: nothing is done and nothing is claimed */
    n.calls = 0;
    CHECK(osk_console_exec("sqv") == 0 && osk_console_exec("sgtm") == 0 && osk_console_exec("coe 5") == 0);
    CHECK(osk_console_exec("fw NoSuchWeather") == 0 && n.calls == 0);
    CHECK(osk_console_exec("player.additem f 1") == 0 && log_has("additem: not available"));
    CHECK(osk_console_exec("kill") == 0 && osk_console_exec("save x") == 0 && osk_console_exec("qqq") == 0);
    CHECK(osk_console_exec("NoSuchCommand") == 0 && log_has("\"NoSuchCommand\" not found"));
    osk_console_set_target(0);
    CHECK(osk_console_exec("resetai") == 0 && n.calls == 0); /* needs a picked reference */
    /* help finds a command by either name */
    osk_console_exec("ClearConsole");
    CHECK(osk_console_log_count() == 0);
    CHECK(osk_console_exec("help toggledetection") == 1 && log_has("ToggleDetection (tdetect)"));
    osk_console_exec("cls");
    CHECK(osk_console_exec("help tdetect 1") == 1 && log_has("ToggleDetection") && !log_has("ToggleGrass"));
    CHECK(osk_console_exec("help qwertyuiop") == 1 && log_has("Nothing matches"));
    osk_console_init();
}

static struct { int n; u32 rgba; char text[64]; } g_drawn;
static void draw_note(void *user, int x, int y, u32 rgba, const char *t) {
    (void)user, (void)x, (void)y;
    g_drawn.n++;
    g_drawn.rgba = rgba;
    snprintf(g_drawn.text, sizeof g_drawn.text, "%s", t);
}
static u32 status_alpha(void) { /* 0: no line */
    const OskUiDraw d = {draw_note, NULL};
    memset(&g_drawn, 0, sizeof g_drawn);
    osk_ui_draw_status(&d);
    return g_drawn.n ? g_drawn.rgba >> 24 : 0;
}
static void test_status_line(void) {
    osk_ui_init();
    osk_ui_open(OSK_UI_NONE);
    OskInput in;
    OskUiContext ctx;
    memset(&in, 0, sizeof in);
    memset(&ctx, 0, sizeof ctx);
    const f32 dt = 1.f / 60.f;
    CHECK(!status_alpha());
    osk_ui_message("GAME SAVED", 2.5f);
    /* in the game no menu is open, and nothing but the tick runs */
    for (int i = 0; i < 60; i++) osk_ui_tick_status(dt);
    CHECK(status_alpha() == 255 && !strcmp(g_drawn.text, "GAME SAVED"));
    for (int i = 0; i < 78; i++) osk_ui_tick_status(dt); /* 2.3 s */
    const u32 fading = status_alpha();
    CHECK(fading > 0 && fading < 255);
    for (int i = 0; i < 14; i++) osk_ui_tick_status(dt); /* 2.53 s */
    CHECK(!status_alpha());
    /* in a menu it lasts as long: the menu's update does not count as well */
    osk_ui_message("GAME SAVED", 2.5f);
    osk_ui_open(OSK_UI_PAUSE);
    for (int i = 0; i < 120; i++) osk_ui_tick_status(dt), osk_ui_update(&in, &ctx, dt);
    CHECK(status_alpha() == 255);
    for (int i = 0; i < 32; i++) osk_ui_tick_status(dt), osk_ui_update(&in, &ctx, dt);
    CHECK(!status_alpha());
    osk_ui_open(OSK_UI_NONE);
}
static void test_over_world(void) {
    osk_ui_init();
    osk_ui_open(OSK_UI_TITLE);
    CHECK(!osk_ui_over_world());
    static const OskUiScreen both[] = {OSK_UI_LOAD, OSK_UI_SETTINGS};
    for (u32 i = 0; i < 2; i++) { osk_ui_open(both[i]); CHECK(!osk_ui_over_world()); } /* under the title */
    /* New Game: the title was the last menu. What opens straight from the game shows the game */
    osk_ui_open(OSK_UI_NONE);
    CHECK(!osk_ui_over_world());
    static const OskUiScreen game[] = {OSK_UI_FAVORITES, OSK_UI_INVENTORY, OSK_UI_MAGIC, OSK_UI_WAIT, OSK_UI_BARTER, OSK_UI_LOCK, OSK_UI_BOOK,
                                       OSK_UI_CRAFT, OSK_UI_TRAIN, OSK_UI_GIFT, OSK_UI_CONTAINER, OSK_UI_TWEEN};
    for (u32 i = 0; i < sizeof game / sizeof *game; i++) {
        osk_ui_open(OSK_UI_TITLE);
        osk_ui_open(OSK_UI_NONE);
        osk_ui_open(game[i]);
        CHECK(osk_ui_over_world());
    }
    osk_ui_open(OSK_UI_PAUSE); /* and these from the pause menu */
    for (u32 i = 0; i < 2; i++) { osk_ui_open(both[i]); CHECK(osk_ui_over_world()); }
    osk_ui_open_credits(); /* on black */
    CHECK(!osk_ui_over_world());
    osk_ui_open(OSK_UI_NONE);
}

static s32 g_qty_result = -999;
static void on_qty_done(void *user, s32 amt) { (void)user; g_qty_result = amt; }

static void test_menus_controls_speech(void) {
    osk_ui_init();

    /* QuantityMenu default threshold = 5 (Skyrim.esm iInventoryAskQuantityAt) */
    CHECK(osk_ui_quantity_threshold() == 5);
    osk_ui_set_quantity_threshold(8);
    CHECK(osk_ui_quantity_threshold() == 8);
    osk_ui_set_quantity_threshold(5);

    g_qty_result = -999;
    CHECK(osk_ui_open_quantity("How many?", 1, 20, 10, on_qty_done, NULL) == 1);
    CHECK(osk_ui_quantity_active() == 1);
    CHECK(osk_ui_quantity_value() == 10);
    OskInput in;
    OskUiContext ctx;
    memset(&in, 0, sizeof in);
    memset(&ctx, 0, sizeof ctx);
    in.pressed = OSK_BTN_RIGHT;
    osk_ui_update(&in, &ctx, 0.016f);
    CHECK(osk_ui_quantity_value() == 11);
    in.pressed = OSK_BTN_CROSS;
    osk_ui_update(&in, &ctx, 0.016f);
    CHECK(osk_ui_quantity_active() == 0);
    CHECK(g_qty_result == 11);

    /* GiftMenu, CreditsMenu, TutorialMenu, Staff Enchanter */
    OskUiGift g;
    memset(&g, 0, sizeof g);
    g.target_ref = 0x1A695u;
    g.name = "Lydia";
    g.disposition = 50;
    CHECK(osk_ui_open_gift(&g) == 1);
    CHECK(osk_ui_screen() == OSK_UI_GIFT);

    osk_ui_open_credits();
    CHECK(osk_ui_screen() == OSK_UI_CREDITS);

    /* Controls Remapping + Conflict Swap + settings.oss roundtrip */
    osk_ui_controls_reset();
    OskUiSettings *s = osk_ui_settings();
    u32 def_act = s->keybinds[OSK_ACT_ACTIVATE];
    u32 def_jmp = s->keybinds[OSK_ACT_JUMP];
    CHECK(def_act != 0 && def_jmp != 0 && def_act != def_jmp);
    CHECK(osk_ui_controls_remap(OSK_ACT_JUMP, def_act) == 1);
    CHECK(s->keybinds[OSK_ACT_JUMP] == def_act);
    CHECK(s->keybinds[OSK_ACT_ACTIVATE] == def_jmp); /* conflict swapped! */
    OskInput pad = {def_act | OSK_BTN_L | OSK_BTN_UP, def_act | OSK_BTN_RIGHT, 0, 0, 0, 0}; /* what the game hears: the moved buttons */
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == (def_jmp | OSK_BTN_L | OSK_BTN_UP) && pad.pressed == (def_jmp | OSK_BTN_EXT_R2));
    char said[96];
    osk_ui_control_names(said, sizeof said, "Press [Activate], [Jump] or [Nothing]; [Move]");
    CHECK(!strcmp(said, "Press Triangle, X or Nothing; the left stick"));

    u8 img[4096];
    u32 n = osk_ui_settings_image(img, sizeof img);
    CHECK(n > sizeof(OskSaveHeader));
    osk_ui_controls_reset();
    CHECK(s->keybinds[OSK_ACT_JUMP] == def_jmp);
    CHECK(osk_ui_settings_from_image(img, n) == 1);
    CHECK(s->keybinds[OSK_ACT_JUMP] == def_act);
    CHECK(s->keybinds[OSK_ACT_ACTIVATE] == def_jmp);
    osk_ui_controls_reset();

    /* The touch halves and the actions beyond the pad's (issue #223): off until chosen */
    CHECK(osk_ui_controls_touch(1) == 0 && osk_ui_controls_button(OSK_ACT_FAVORITES) == OSK_BTN_UP && !osk_ui_controls_button(OSK_ACT_WAIT));
    CHECK(osk_ui_controls_remap(OSK_ACT_WAIT, OSK_BTN_START) == 0); /* nothing to swap: the settings would be out of reach */
    CHECK(s->keybinds[OSK_ACT_JOURNAL] == OSK_BTN_START);
    CHECK(osk_ui_controls_remap(OSK_ACT_TWEEN, OSK_BTN_FRONT_LEFT) == 1 && osk_ui_controls_remap(OSK_ACT_WAIT, OSK_BTN_SELECT) == 1);
    CHECK(osk_ui_controls_remap(OSK_ACT_MAP, OSK_BTN_REAR_RIGHT) == 1);
    CHECK(osk_ui_controls_touch(1) == (OSK_BTN_FRONT_LEFT | OSK_BTN_REAR_RIGHT) && osk_ui_controls_touch(0) == 0);
    pad = (OskInput){OSK_BTN_SELECT | OSK_BTN_FRONT_LEFT | OSK_BTN_REAR_LEFT, OSK_BTN_SELECT | OSK_BTN_REAR_RIGHT, 0, 0, 0, 0};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == (OSK_BTN_DO_WAIT | OSK_BTN_SELECT) && pad.pressed == (OSK_BTN_DO_WAIT | OSK_BTN_DO_MAP));
    osk_ui_control_names(said, sizeof said, "[Wait], [Tween Menu], [Favorites], [Quick Magic]");
    CHECK(!strcmp(said, "Select, Screen: left, Up, Quick Magic"));
    CHECK(!strcmp(osk_ui_controls_button_name(OSK_BTN_FRONT_LEFT), "UnknownKey") && !strcmp(osk_ui_controls_button_name(OSK_BTN_CROSS), "PS3_A"));
    n = osk_ui_settings_image(img, sizeof img);
    osk_ui_controls_reset();
    CHECK(osk_ui_controls_touch(1) == 0);
    CHECK(osk_ui_settings_from_image(img, n) == 1 && osk_ui_controls_button(OSK_ACT_MAP) == OSK_BTN_REAR_RIGHT);
    CHECK(osk_ui_controls_remap(OSK_ACT_MAP, OSK_BTN_REAR_RIGHT) == 1 && !osk_ui_controls_button(OSK_ACT_MAP)); /* once more: given back */
    {   /* a settings file from before them, with an action on the favorites' button: they get the one that is free */
        u8 old[4096];
        osk_ui_controls_reset();
        s->keybinds[OSK_ACT_SPRINT] = OSK_BTN_UP;
        OskSaveWriter w;
        OskSaveMeta meta;
        memset(&meta, 0, sizeof meta), meta.label = "settings";
        osk_save_writer_init(&w, old, sizeof old);
        osk_save_put(&w, OSK_FOURCC('S', 'E', 'T', 'T'), 1, s, (u32)offsetof(OskUiSettings, more_binds));
        n = osk_save_finish(&w, &meta);
        osk_ui_controls_reset();
        CHECK(osk_ui_controls_remap(OSK_ACT_WAIT, OSK_BTN_REAR_LEFT) == 1);
        CHECK(osk_ui_settings_from_image(old, n) == 1);
        CHECK(osk_ui_controls_button(OSK_ACT_SPRINT) == OSK_BTN_UP && osk_ui_controls_button(OSK_ACT_FAVORITES) == OSK_BTN_CIRCLE);
        CHECK(!osk_ui_controls_button(OSK_ACT_WAIT));
    }
    osk_ui_controls_reset();

    /* L2, R2, L3, R3 of a controller: beside the pad's own until they are given something, then that alone */
    pad = (OskInput){OSK_BTN_EXT_L2 | OSK_BTN_EXT_R3, OSK_BTN_EXT_R2, 0.5f, -0.25f, 0.75f, 1.f};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == (OSK_BTN_EXT_L2 | OSK_BTN_EXT_R3) && pad.pressed == OSK_BTN_EXT_R2 && pad.lx == 0.5f && pad.ry == 1.f);
    CHECK(osk_ui_controls_remap(OSK_ACT_JUMP, OSK_BTN_EXT_L2) == 1 && osk_ui_controls_remap(OSK_ACT_WAIT, OSK_BTN_EXT_R2) == 1);
    CHECK(osk_ui_controls_remap(OSK_ACT_SHOUT, OSK_BTN_EXT_L3) == 1);
    pad = (OskInput){OSK_BTN_EXT_L2 | OSK_BTN_TRIANGLE, OSK_BTN_EXT_R2 | OSK_BTN_EXT_L3, 0, 0, 0, 0};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == OSK_BTN_TRIANGLE && pad.pressed == (OSK_BTN_DO_WAIT | OSK_BTN_EXT_R2)); /* no sprint, no sneak; triangle is free now */
    CHECK(!strcmp(osk_ui_controls_button_name(OSK_BTN_EXT_L2), "PS3_LT"));
    osk_ui_control_names(said, sizeof said, "[Jump] [Wait] [Shout] [Move]");
    CHECK(!strcmp(said, "L2 R2 L3 the left stick"));
    CHECK(osk_ui_controls_remap(OSK_ACT_SPRINT, OSK_BTN_EXT_L2) == 1 && osk_ui_controls_button(OSK_ACT_JUMP) == OSK_BTN_CIRCLE); /* they swap like the others */
    s->swap_sticks = 1; /* the right stick walks */
    pad = (OskInput){0, 0, 0.5f, -0.25f, 0.75f, 1.f};
    osk_ui_controls_apply(&pad);
    CHECK(pad.lx == 0.75f && pad.ly == 1.f && pad.rx == 0.5f && pad.ry == -0.25f);
    osk_ui_control_names(said, sizeof said, "[Look], [Move]");
    CHECK(!strcmp(said, "the left stick, the right stick"));
    n = osk_ui_settings_image(img, sizeof img);
    osk_ui_controls_reset();
    CHECK(!s->swap_sticks);
    CHECK(osk_ui_settings_from_image(img, n) == 1 && s->swap_sticks == 1 && osk_ui_controls_button(OSK_ACT_WAIT) == OSK_BTN_EXT_R2);
    osk_ui_controls_reset();
    /* the direction pad's left and right are the favorites' quick keys while no action has them (issue #297); any action but the journal
     * can be without a button */
    pad = (OskInput){OSK_BTN_LEFT, OSK_BTN_LEFT, 0, 0, 0, 0};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == OSK_BTN_LEFT && pad.pressed == OSK_BTN_LEFT); /* the view's */
    CHECK(osk_ui_controls_clear(OSK_ACT_POV) == 1 && osk_ui_controls_clear(OSK_ACT_SHOUT) == 1 && !osk_ui_controls_button(OSK_ACT_POV));
    pad = (OskInput){OSK_BTN_LEFT | OSK_BTN_RIGHT, OSK_BTN_RIGHT, 0, 0, 0, 0};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == (OSK_BTN_DO_KEY1 | OSK_BTN_DO_KEY2) && pad.pressed == OSK_BTN_DO_KEY2);
    CHECK(osk_ui_controls_remap(OSK_ACT_MAGIC, OSK_BTN_LEFT) == 1);
    pad = (OskInput){OSK_BTN_LEFT, OSK_BTN_LEFT, 0, 0, 0, 0};
    osk_ui_controls_apply(&pad);
    CHECK(pad.buttons == OSK_BTN_DO_MAGIC);
    CHECK(osk_ui_controls_clear(OSK_ACT_JOURNAL) == 0 && osk_ui_controls_button(OSK_ACT_JOURNAL) == OSK_BTN_START);
    osk_ui_controls_reset();

    /* the original's brightness slider: fGamma:Display 1.4 to 0.6, in the middle 1; kept with the settings */
    CHECK(s->brightness == 0.5f);
    CHECK_NEAR(osk_ui_gamma(), 1.0f, 1e-6f);
    s->brightness = 1.f;
    CHECK_NEAR(osk_ui_gamma(), 0.6f, 1e-6f);
    n = osk_ui_settings_image(img, sizeof img);
    s->brightness = 0.f;
    CHECK_NEAR(osk_ui_gamma(), 1.4f, 1e-6f);
    CHECK(osk_ui_settings_from_image(img, n) == 1 && s->brightness == 1.f);
    s->brightness = 0.5f;

    /* Speech check tags & Skyrim.esm GMST formulas */
    char fmt[128];
    osk_ui_talk_format_choice("Let me pass.", OSK_SPEECH_PERSUADE, 0, fmt, sizeof fmt);
    CHECK(strstr(fmt, "(Persuade)") != NULL);
    osk_ui_talk_format_choice("Back off.", OSK_SPEECH_INTIMIDATE, 0, fmt, sizeof fmt);
    CHECK(strstr(fmt, "(Intimidate)") != NULL);
    osk_ui_talk_format_choice("Look the other way.", OSK_SPEECH_BRIBE, 125, fmt, sizeof fmt);
    CHECK(strstr(fmt, "(Bribe: 125 Gold)") != NULL);

    /* Skyrim.esm GLOB SpeechVeryEasy .. SpeechVeryHard; the Amulet of Articulation is worth 10 */
    static const f32 k_need[5] = {10.0f, 25.0f, 50.0f, 75.0f, 100.0f};
    for (int t = 0; t < 5; t++) {
        CHECK(osk_ui_talk_speech_check(k_need[t], t, 0) == 1);
        CHECK(osk_ui_talk_speech_check(k_need[t] - 1.0f, t, 0) == 0);
        CHECK(osk_ui_talk_speech_check(k_need[t] - 10.0f, t, 1) == 1);
        CHECK(osk_ui_talk_speech_check(k_need[t] - 11.0f, t, 1) == 0);
    }
}

/* What the crafting, lockpicking and training menus reckon with, without records: the game's own defaults. */
static void test_menu_formulas(void) {
    /* locks: the tier a level falls in; at skill 20 the sweet spot (x 0.94), the part around it (x 1.075), how long a pick lasts (x 1.1) */
    static const struct { u32 level; int tier; } tiers[] = {{0, 0}, {1, 0}, {24, 0}, {25, 1}, {49, 1}, {50, 2}, {74, 2}, {75, 3}, {99, 3}, {100, 4}, {255, 4}};
    static const f32 at20[5][3] = {{28.2f, 23.65f, 2.2f}, {14.1f, 19.35f, 1.1f}, {7.05f, 15.05f, 0.825f}, {3.525f, 10.75f, 0.55f}, {1.7625f, 6.45f, 0.275f}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(tiers); i++) CHECK(ui_lock_tier(tiers[i].level) == tiers[i].tier);
    for (int t = 0; t < 5; t++) {
        const UiLockTuning a = ui_lock_tuning(t, 20.f, 1.f, 0), perk = ui_lock_tuning(t, 20.f, 2.f, 0), master = ui_lock_tuning(t, 100.f, 1.f, 0);
        CHECK_NEAR(a.sweet, at20[t][0], 1e-3f);
        CHECK_NEAR(a.partial, at20[t][1], 1e-3f);
        CHECK_NEAR(a.breaks, at20[t][2], 1e-4f);
        CHECK_NEAR(perk.sweet, 2.f * at20[t][0], 1e-3f);
        CHECK_NEAR(perk.partial, at20[t][1], 1e-3f);
        CHECK_NEAR(master.sweet / a.sweet, 1.42f / 0.94f, 1e-3f);
        CHECK_NEAR(master.breaks / a.breaks, 1.5f / 1.1f, 1e-3f);
    }
    /* training: 10, 30 above 50, 50 above 75 a level, and 50 */
    static const s32 train[][2] = {{0, 50}, {15, 200}, {50, 550}, {51, 1580}, {75, 2300}, {76, 3850}, {99, 5000}};
    for (u32 i = 0; i < OSK_ARRAY_COUNT(train); i++) CHECK(ui_train_cost((f32)train[i][0]) == train[i][1]);
    /* tempering: the skill Superior (2) to Legendary (6) and the one beyond are first reached at; without and with the metal's perk */
    static const f32 first[2][6] = {{31, 65, 100, 134, 168, 203}, {22, 40, 57, 74, 91, 108}};
    CHECK(osk_item_quality(14.f, 0) == 1 && osk_item_quality(14.f, 1) == 1);
    for (int perk = 0; perk < 2; perk++)
        for (u32 q = 0; q < 6; q++) {
            CHECK(osk_item_quality(first[perk][q], perk) == q + 2);
            CHECK(osk_item_quality(first[perk][q] - 1.f, perk) == q + 1);
        }
    CHECK_NEAR(osk_item_quality_health(1), 1.1f, 1e-5f);
    CHECK_NEAR(osk_item_quality_health(6), 1.6f, 1e-5f);
    /* Smithing: 3 x value^0.65 + 25 for a thing made, (8 x value^0.6 + 25) x what its health gained for one improved */
    CHECK_NEAR(ui_smith_make_xp(100, 1), 84.858f, 0.01f);
    CHECK_NEAR(ui_smith_make_xp(10, 10), 84.858f, 0.01f);
    CHECK_NEAR(ui_smith_improve_xp(100, 1.f, 1.2f), 30.358f, 0.01f);
    CHECK(ui_smith_improve_xp(100, 1.2f, 1.1f) == 0.f);
    /* Alchemy: 4, half as much again at skill 100; perks and Fortify Alchemy multiply */
    CHECK_NEAR(ui_alchemy_power(15.f, 1.f, 0.f), 4.3f, 1e-4f);
    CHECK_NEAR(ui_alchemy_power(100.f, 1.f, 0.f), 6.f, 1e-4f);
    CHECK_NEAR(ui_alchemy_power(100.f, 2.f, 50.f), 18.f, 1e-4f);
    /* Enchanting: magnitude a quarter more at 100, next to nothing before; the soul is the charge; skill halves and more what a hit takes */
    CHECK_NEAR(ui_enchant_strength(15.f, 0.f, 1.f), 1.00044f, 1e-4f);
    CHECK_NEAR(ui_enchant_strength(50.f, 0.f, 1.f), 1.05294f, 1e-4f);
    CHECK_NEAR(ui_enchant_strength(99.f, 0.f, 2.f), 2.495f, 1e-4f);
    CHECK_NEAR(ui_enchant_strength(50.f, 98.f, 1.f), 1.2475f, 1e-4f);
    static const f32 charge[6] = {0, 250, 500, 1000, 2000, 3000};
    for (u32 i = 1; i < 6; i++) CHECK(ui_enchant_max_charge(i) == charge[i]);
    CHECK_NEAR(ui_enchant_strike_cost(10.f, 0.f), 37.768f, 0.01f);
    CHECK_NEAR(ui_enchant_strike_cost(10.f, 50.f), 18.884f, 0.01f);
    CHECK_NEAR(ui_enchant_strike_cost(10.f, 100.f), 11.062f, 0.01f);
    CHECK(ui_enchant_strike_cost(0.f, 50.f) == 0.f);
}

/* Names in other alphabets: kept by the filter, never cut inside a letter. */
static void test_other_alphabets(void) {
    char s[32], cut[8];
    osk_ui_sanitize(s, sizeof s, "Меч, щит\n");
    CHECK(!strcmp(s, "Меч. щит "));
    osk_ui_sanitize(cut, sizeof cut, "Железо"); /* 7 bytes of room: three letters and a half */
    CHECK(!strcmp(cut, "Жел"));
    snprintf(cut, sizeof cut, "%s", "ab\xE2\x80\x99"), cut[4] = 0;
    osk_utf8_trim(cut);
    CHECK(!strcmp(cut, "ab"));
    snprintf(cut, sizeof cut, "%s", "Щит"), osk_utf8_trim(cut);
    CHECK(!strcmp(cut, "Щит"));
    cut[0] = 0, osk_utf8_trim(cut);
    CHECK(!cut[0]);
    OskMadeItem m;
    OskItemInfo it;
    memset(&m, 0, sizeof m);
    m.base = 0x12EB7, m.quality = 6;
    for (u32 i = 0; i + 2u < sizeof m.name; i += 2) memcpy(m.name + i, "Щ", 2);
    osk_item_preview(&m, &it); /* longer than the saved name's 44 bytes, whole letters */
    CHECK(strstr(it.name, "Щ (") != NULL && it.name[strlen(it.name) - 1] == ')');
}

static void test_racemenu_chargen_ime(void) {
    CHECK(osk_cg_vampire_race_form(0x13746u) == 0x88794u); /* Nord <-> NordVampire */
    CHECK(osk_cg_base_race_form(0x88794u) == 0x13746u);

    OskCgLook look;
    memset(&look, 0, sizeof look);
    look.race = 0x13746u;

    /* RaceMenu Facial Hair category & RaceSexCamera orbit/zoom */
    OskRaceMenu *rm = osk_racemenu_create();
    CHECK(rm != NULL);
    osk_racemenu_open(rm, &look, 0);
    OskRaceCamera cam0, cam1;
    osk_racemenu_camera(rm, &cam0);
    OskRaceMenuInput rin;
    memset(&rin, 0, sizeof rin);
    rin.rx = 1.0f;
    rin.pressed = OSK_RM_BTN_TRIANGLE;
    osk_racemenu_update(rm, &rin, 0.25f);
    osk_racemenu_camera(rm, &cam1);
    CHECK(fabsf(cam1.yaw - cam0.yaw) > 0.1f);
    CHECK(fabsf(cam1.zoom - cam0.zoom) > 0.1f);
    osk_racemenu_destroy(rm);

    /* Native Vita IME abstraction cleanly reports unavailable on host (triggers D-pad fallback) */
    CHECK(osk_ime_available() == 0);
    CHECK(osk_ime_open("Name", "Prisoner", 32) == 0);
    char ibuf[32];
    CHECK(osk_ime_poll(ibuf, sizeof ibuf) == -1);
    osk_ime_close();
}

static void count_swf_quads(void *user, const SwfQuad *q) {
    (void)q;
    (*(u32 *)user)++;
}

static void test_swf_vector_and_morph(void) {
    /* MorphShape interpolation helpers */
    f32 a[4] = {0.0f, 10.0f, 100.0f, 200.0f};
    f32 b[4] = {20.0f, 30.0f, 200.0f, 400.0f};
    f32 out[4];
    swfi_morph_lerp_rect(a, b, 0.5f, out);
    CHECK_NEAR(out[0], 10.0f, 0.001f);
    CHECK_NEAR(out[1], 20.0f, 0.001f);
    CHECK_NEAR(out[2], 150.0f, 0.001f);
    CHECK_NEAR(out[3], 300.0f, 0.001f);

    u32 c = swfi_morph_lerp_rgba(0x00000000u, 0xFF804020u, 0.5f);
    CHECK(((c >> 24) & 0xFFu) >= 127 && ((c >> 24) & 0xFFu) <= 128);
    CHECK(((c >> 16) & 0xFFu) == 64);

    /* Minimal valid OSWF v2 movie (1 empty root sprite frame) to test MovieClip vector drawing API */
    u32 pak[48];
    memset(pak, 0, sizeof pak);
    f32 sw = 1280.0f, sh = 720.0f, fps = 30.0f;
    pak[0] = 0x4657534Fu; /* 'OSWF' */
    pak[1] = 2u;
    memcpy(&pak[2], &sw, 4);
    memcpy(&pak[3], &sh, 4);
    memcpy(&pak[4], &fps, 4);
    pak[5] = 1u;   /* 1 char (root sprite) */
    pak[6] = 128u; /* char table offset */
    pak[17] = 0u;  /* root char index */
    pak[19] = (u32)sizeof(pak);
    /* char 0 at byte 128 (pak[32..33]): kind=2 (sprite), offset=144 */
    pak[32] = 2u;
    pak[33] = 144u;
    /* sprite header at byte 144 (pak[36..39]): nframes=1, frames_off=168, nlabels=0, labels_off=168 */
    pak[36] = 1u;
    pak[37] = 168u;
    pak[38] = 0u;
    pak[39] = 168u;
    /* frame 0 at byte 168 (pak[42..45]): all zeros (0 places, 0 actions) */

    SwfPlayer *p = swf_open(pak, sizeof pak, NULL, NULL);
    CHECK(p != NULL);
    if (p) {
        SwfVal fill_args[2] = {swf_num(0xFF0000), swf_num(100)};
        SwfVal line_args[3] = {swf_num(2), swf_num(0x00FF00), swf_num(100)};
        SwfVal p0[2] = {swf_num(10), swf_num(10)};
        SwfVal p1[2] = {swf_num(110), swf_num(10)};
        SwfVal p2[2] = {swf_num(110), swf_num(60)};
        SwfVal cv[4] = {swf_num(60), swf_num(90), swf_num(10), swf_num(60)};

        swf_call(p, "beginFill", 2, fill_args);
        swf_call(p, "lineStyle", 3, line_args);
        swf_call(p, "moveTo", 2, p0);
        swf_call(p, "lineTo", 2, p1);
        swf_call(p, "lineTo", 2, p2);
        swf_call(p, "curveTo", 4, cv);
        swf_call(p, "endFill", 0, NULL);

        u32 qcount = 0;
        swf_draw(p, count_swf_quads, &qcount);
        CHECK(qcount > 0); /* emitted vector fill + stroke quads! */

        swf_call(p, "clear", 0, NULL);
        qcount = 0;
        swf_draw(p, count_swf_quads, &qcount);
        CHECK(qcount == 0);
        swf_close(p);
    }
}

/* ============================================================================
 * 3. RUNTIME SKYRIM.INI / SKYRIMPREFS.INI PARSER
 * ============================================================================ */

static void test_ini_parser(void) {
    OskGameSettings gs;
    OskIniOverrides ini;
    osk_game_settings_defaults(&gs);
    osk_ini_defaults(&ini);

    CHECK_NEAR(ini.autosave_every_x_mins, 15.0f, 0.001f);
    CHECK_NEAR(ini.reverb_transition_time, 2.0f, 0.001f);
    CHECK_NEAR(ini.non_highlight_speech_atten, -6.0f, 0.001f);
    CHECK_NEAR(ini.highlight_speech_overlap, 0.5f, 0.001f);
    CHECK(ini.inventory_ask_quantity_at == 5);

    const char *sample =
        "; Skyrim.ini test override\n"
        "[General]\n"
        "fDefaultWorldFOV = 85.0\n"
        "uExterior Cell Buffer = 48\n"
        "[Gameplay]\n"
        "iDifficulty = 4\n"
        "fTimescale = 10\n"
        "[Interface]\n"
        "iInventoryAskQuantityAt = 7\n"
        "bDialogueSubtitles = 1\n"
        "[Audio]\n"
        "fReverbTransitionTime = 3.5\n"
        "fNonHighlightSpeechAtten = -9.0\n"
        "fAudioMasterVolume = 0.75\n"
        "[SaveGame]\n"
        "bDisableAutoSave = 0\n"
        "fAutosaveEveryXMins = 5.0\n"
        "bSaveOnRest = 0\n"
        "[Combat]\n"
        "fSneakMaxDistance = 2200.0\n"
        "[LOD]\n"
        "fLODFadeOutMultActors = 9.0\n"
        "bDisplayLODLand = 0\n";

    int n = osk_settings_parse_ini_buffer(&gs, &ini, sample, strlen(sample));
    CHECK(n >= 14);
    CHECK_NEAR(gs.fov_4_3, 85.0f * (3.14159265f / 180.0f), 0.002f);
    CHECK(ini.exterior_cell_buffer == 48u);
    CHECK(ini.difficulty == 4);
    CHECK_NEAR(ini.timescale, 10.0f, 0.001f);
    CHECK(ini.inventory_ask_quantity_at == 7);
    CHECK(ini.dialogue_subtitles == 1);
    CHECK_NEAR(ini.reverb_transition_time, 3.5f, 0.001f);
    CHECK_NEAR(ini.non_highlight_speech_atten, -9.0f, 0.001f);
    CHECK_NEAR(ini.master_volume, 0.75f, 0.001f);
    CHECK_NEAR(ini.autosave_every_x_mins, 5.0f, 0.001f);
    CHECK(ini.save_on_rest == 0);
    CHECK_NEAR(ini.sneak_max_distance, 2200.0f, 0.001f);
    CHECK_NEAR(ini.lod_fade_actors, 9.0f, 0.001f);
    CHECK(ini.display_lod_land == 0);

    /* Non-existent file returns -1 with zero side effects */
    CHECK(osk_settings_load_ini(&gs, &ini, "/tmp/osk_does_not_exist_99999.ini") == -1);

    /* Real file load updates global osk_settings_ini() */
    const char *tmp_ini = "/tmp/osk_parity_test_skyrim.ini";
    FILE *fp = fopen(tmp_ini, "wb");
    CHECK(fp != NULL);
    if (fp) {
        fwrite(sample, 1, strlen(sample), fp);
        fclose(fp);
        int loaded = osk_settings_load_ini(&gs, NULL, tmp_ini);
        CHECK(loaded >= 14);
        CHECK_NEAR(osk_settings_ini()->autosave_every_x_mins, 5.0f, 0.001f);
        remove(tmp_ini);
    }
}

/* ============================================================================
 * 4. SAVE SYSTEM PARITY: 64 MANUAL + 3 ROTATING AUTOSAVES + THMB + PHYS/WSTA/XDAT
 * ============================================================================ */

static OskSaveIoResult wait_save_io(void) {
    OskSaveIoResult r;
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 5000; i++) {
        if (osk_save_io_poll(&r)) return r;
        osk_thread_sleep_us(500);
    }
    CHECK(0 && "save IO timed out");
    return r;
}

static void test_save_parity(void) {
    const char *dir = "/tmp/osk_parity_saves_test/";
    mkdir(dir, 0755);

    /* Slot constants & paths */
    CHECK(OSK_SAVE_MANUAL_SLOTS == 64);
    CHECK(OSK_SAVE_AUTO_SLOTS == 3);
    CHECK(OSK_SAVE_TOTAL_SLOTS == 68);
    CHECK(osk_save_io_init(dir, 1u << 20) == OSK_OK);

    char p[256];
    osk_save_slot_path(OSK_SAVE_SLOT_QUICK, p, sizeof p);
    CHECK(strstr(p, "quicksave.oss") != NULL);
    osk_save_slot_path(64, p, sizeof p);
    CHECK(strstr(p, "slot64.oss") != NULL);
    osk_save_slot_path(OSK_SAVE_SLOT_AUTO_BASE + 0, p, sizeof p);
    CHECK(strstr(p, "autosave1.oss") != NULL);
    osk_save_slot_path(OSK_SAVE_SLOT_AUTO_BASE + 2, p, sizeof p);
    CHECK(strstr(p, "autosave3.oss") != NULL);

    /* Clean any leftover test slots */
    for (int s = 0; s <= OSK_SAVE_SLOT_SETTINGS; s++) {
        osk_save_io_delete(s);
        wait_save_io();
    }

    /* 1) Thumbnail downsample (256x144 RGBA -> 128x72 RGB565 = 18 KB) + PHYS + WSTA + XDAT roundtrip */
    static u8 src_rgba[256 * 144 * 4];
    for (u32 y = 0; y < 144; y++) {
        for (u32 x = 0; x < 256; x++) {
            u32 idx = (y * 256 + x) * 4;
            src_rgba[idx + 0] = (u8)x;
            src_rgba[idx + 1] = (u8)(y * 255 / 143);
            src_rgba[idx + 2] = 128;
            src_rgba[idx + 3] = 255;
        }
    }
    static u16 thumb565[OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H];
    u32 tbytes = osk_save_thumb_downsample_rgba(src_rgba, 256, 144, 256 * 4,
                                                OSK_SAVE_THUMB_W, OSK_SAVE_THUMB_H,
                                                OSK_SAVE_THUMB_FMT_RGB565, thumb565);
    CHECK(tbytes == OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H * 2u); /* 18,432 bytes */

    OskSavePhysBody phys_in[2] = {
        {0x1001u, 0x2000u, {10.0f, 20.0f, 30.0f}, {0, 0, 0, 1}, {1, 0, 0}, {0, 0.5f, 0}, 1u},
        {0x1002u, 0x2000u, {-5.0f, 12.0f, 3.5f},  {0, 0.707f, 0, 0.707f}, {0, 0, 0}, {0, 0, 0}, 2u},
    };
    OskSaveWorldState ws_in;
    memset(&ws_in, 0, sizeof ws_in);
    ws_in.weather_form = 0x00081Au;
    ws_in.prev_weather_form = 0x0010E1F2u;
    ws_in.weather_blend = 0.65f;
    ws_in.imad_form = 0x000AA01u;
    ws_in.imad_strength = 0.8f;
    ws_in.timescale = 20.0f;
    OskSaveDoorState doors_in[1] = {{0x3001u, 2, 50, 0, 0, 1.0f}};
    OskSaveAnimState anims_in[1] = {{0x4001u, 0xDEADBEEFu, 1.25f, 1u}};
    OskSaveExtraData xdat_in[1];
    memset(xdat_in, 0, sizeof xdat_in);
    xdat_in[0].ref_form = 0x5001u;
    xdat_in[0].owner_form = 0x14u;
    xdat_in[0].ench_form = 0x4605Au;
    xdat_in[0].charge = 750.0f;
    xdat_in[0].health_pct = 1.4f;
    xdat_in[0].soul_level = 5;
    xdat_in[0].poison_form = 0x73F30u;
    xdat_in[0].poison_count = 2;
    snprintf(xdat_in[0].custom_name, sizeof xdat_in[0].custom_name, "Flamefang");

    static u8 save_buf[65536];
    OskSaveWriter w;
    osk_save_writer_init(&w, save_buf, sizeof save_buf);
    u32 plyr_dummy = 0x12345678u;
    osk_save_put(&w, OSK_SAVE_CHUNK_PLAYER, 1u, &plyr_dummy, sizeof plyr_dummy);
    osk_save_put_thumb(&w, OSK_SAVE_THUMB_W, OSK_SAVE_THUMB_H, OSK_SAVE_THUMB_FMT_RGB565, thumb565);
    osk_save_put_phys(&w, phys_in, 2);
    osk_save_put_wsta(&w, &ws_in, doors_in, 1, anims_in, 1);
    osk_save_put_xdat(&w, xdat_in, 1);

    OskSaveMeta meta;
    memset(&meta, 0, sizeof meta);
    meta.save_index = 100;
    meta.label = "Whiterun";
    meta.name = "Dovahkiin";
    meta.level = 15;
    u32 img_sz = osk_save_finish(&w, &meta);
    CHECK(img_sz > 18432u);

    /* Write into manual slot 64 (proving expansion to 64 manual slots!) */
    CHECK(osk_save_io_write(64, save_buf, img_sz) == OSK_OK);
    OskSaveIoResult r = wait_save_io();
    CHECK(r.result == OSK_OK);
    CHECK(osk_save_io_slot(64) != NULL && osk_save_io_slot(64)->valid == 1);
    CHECK(osk_save_io_latest() == 64);
    CHECK(osk_save_io_max_index() == 100u);

    /* Fast direct file thumbnail reader (without full save load) */
    osk_save_slot_path(64, p, sizeof p);
    OskSaveThumbHeader fth;
    static u16 read_thumb[OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H];
    u32 rbytes = 0;
    CHECK(osk_save_read_file_thumb(p, &fth, read_thumb, sizeof read_thumb, &rbytes) == OSK_OK);
    CHECK(fth.width == OSK_SAVE_THUMB_W && fth.height == OSK_SAVE_THUMB_H && fth.format == OSK_SAVE_THUMB_FMT_RGB565);
    CHECK(rbytes == tbytes && memcmp(read_thumb, thumb565, tbytes) == 0);

    static u8 rgba_out[OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H * 4];
    CHECK(osk_save_thumb_to_rgba(&fth, read_thumb, rgba_out, sizeof rgba_out) == 1);
    CHECK(rgba_out[3] == 255 && rgba_out[(OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H - 1) * 4 + 0] > 240);

    /* Full read & verify all chunks */
    CHECK(osk_save_io_read(64) == OSK_OK);
    r = wait_save_io();
    CHECK(r.result == OSK_OK && r.size == img_sz);
    OskSaveImage img;
    CHECK(osk_save_parse(r.data, r.size, &img) == OSK_OK);

    OskSaveThumbHeader th2;
    const void *tpix = NULL;
    u32 tb2 = 0;
    CHECK(osk_save_read_thumb(&img, &th2, &tpix, &tb2) == 1 && tb2 == tbytes);

    OskSavePhysBody phys_out[4];
    CHECK(osk_save_read_phys(&img, phys_out, 4) == 2);
    CHECK(phys_out[0].ref_form == 0x1001u && phys_out[1].flags == 2u);
    CHECK_NEAR(phys_out[0].pos[2], 30.0f, 0.001f);

    OskSaveWorldState ws_out;
    OskSaveDoorState doors_out[4];
    OskSaveAnimState anims_out[4];
    u32 nd = 0, na = 0;
    CHECK(osk_save_read_wsta(&img, &ws_out, doors_out, 4, &nd, anims_out, 4, &na) == 1);
    CHECK(ws_out.weather_form == 0x00081Au && nd == 1 && na == 1);
    CHECK(doors_out[0].ref_form == 0x3001u && doors_out[0].open_state == 2);
    CHECK(anims_out[0].anim_hash == 0xDEADBEEFu);

    OskSaveExtraData xdat_out[4];
    CHECK(osk_save_read_xdat(&img, xdat_out, 4) == 1);
    CHECK(xdat_out[0].ench_form == 0x4605Au && strcmp(xdat_out[0].custom_name, "Flamefang") == 0);

    /* 2) Backwards compatibility: legacy save with ONLY PLYR chunk (no THMB/PHYS/WSTA/XDAT) */
    osk_save_writer_init(&w, save_buf, sizeof save_buf);
    osk_save_put(&w, OSK_SAVE_CHUNK_PLAYER, 1u, &plyr_dummy, sizeof plyr_dummy);
    meta.save_index = 5;
    u32 leg_sz = osk_save_finish(&w, &meta);
    OskSaveImage leg_img;
    CHECK(osk_save_parse(save_buf, leg_sz, &leg_img) == OSK_OK);
    CHECK(osk_save_read_thumb(&leg_img, &th2, &tpix, &tb2) == 0);
    CHECK(osk_save_read_phys(&leg_img, phys_out, 4) == 0);
    CHECK(osk_save_read_wsta(&leg_img, &ws_out, doors_out, 4, &nd, anims_out, 4, &na) == 0);
    CHECK(osk_save_read_xdat(&leg_img, xdat_out, 4) == 0);

    /* 3) Rotating Autosaves (autosave1..3.oss) + triggers + toggles + fAutosaveEveryXMins timer */
    osk_save_autosave_reset();
    OskAutosaveConfig ac;
    osk_save_autosave_get_config(&ac);
    ac.on_rest = 0; /* disable rest autosave */
    ac.every_x_mins = 1.0f; /* 60 s menu timer */
    osk_save_autosave_configure(&ac);

    CHECK(osk_save_request_autosave(OSK_AUTOSAVE_REST) == 0);   /* suppressed! */
    CHECK(osk_save_request_autosave(OSK_AUTOSAVE_TRAVEL) == 1); /* allowed */

    int aslot = -1;
    OskAutosaveReason areason = OSK_AUTOSAVE_NONE;
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 1);
    CHECK(aslot == OSK_SAVE_SLOT_AUTO_BASE + 0 && areason == OSK_AUTOSAVE_TRAVEL);

    /* Write autosave 1, 2, 3 to disk with increasing save_index 101, 102, 103 */
    for (int i = 0; i < 3; i++) {
        osk_save_writer_init(&w, save_buf, sizeof save_buf);
        osk_save_put(&w, OSK_SAVE_CHUNK_PLAYER, 1u, &plyr_dummy, sizeof plyr_dummy);
        meta.save_index = (u32)(101 + i);
        meta.flags = OSK_SAVEF_AUTO;
        u32 sz = osk_save_finish(&w, &meta);
        CHECK(osk_save_io_write(OSK_SAVE_SLOT_AUTO_BASE + i, save_buf, sz) == OSK_OK);
        r = wait_save_io();
        CHECK(r.result == OSK_OK);
    }
    CHECK(osk_save_io_latest() == OSK_SAVE_SLOT_AUTO_BASE + 2);
    /* All 3 autosaves exist (idx 101, 102, 103) -> oldest is autosave1 (slot 65)! */
    CHECK(osk_save_next_auto_slot() == OSK_SAVE_SLOT_AUTO_BASE + 0);

    /* Overwrite autosave1 with idx 104 -> oldest becomes autosave2 (slot 66)! */
    osk_save_writer_init(&w, save_buf, sizeof save_buf);
    osk_save_put(&w, OSK_SAVE_CHUNK_PLAYER, 1u, &plyr_dummy, sizeof plyr_dummy);
    meta.save_index = 104;
    meta.flags = OSK_SAVEF_AUTO;
    u32 sz = osk_save_finish(&w, &meta);
    CHECK(osk_save_io_write(OSK_SAVE_SLOT_AUTO_BASE + 0, save_buf, sz) == OSK_OK);
    wait_save_io();
    CHECK(osk_save_next_auto_slot() == OSK_SAVE_SLOT_AUTO_BASE + 1);

    /* Menu timer trigger (fAutosaveEveryXMins = 1.0 -> 60s) */
    osk_save_autosave_tick(30.0f, 0);
    osk_save_autosave_tick(1.0f, 1); /* only 31s -> should NOT fire */
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 0);
    osk_save_autosave_tick(35.0f, 0); /* 66s total, leave menu */
    osk_save_autosave_tick(0.1f, 1);  /* re-enter menu after >= 60s -> fires! */
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 1);
    CHECK(areason == OSK_AUTOSAVE_MENU_TIMER && aslot == OSK_SAVE_SLOT_AUTO_BASE + 1);
    /* TESV.exe: the timer counts from the last save of any kind; no menu save in combat or at <= 25% health */
    osk_save_autosave_get_config(&ac);
    CHECK_NEAR(ac.pause_health_limit, 0.25f, 1e-6f);
    osk_save_autosave_tick(0.1f, 0);
    osk_save_autosave_tick(70.0f, 0);
    osk_save_autosave_note_saved(); /* a manual save just now */
    osk_save_autosave_tick(0.1f, 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 0);
    osk_save_autosave_tick(70.0f, 0);
    osk_save_autosave_set_player(1, 1.0f); /* in combat */
    osk_save_autosave_tick(0.1f, 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 0);
    osk_save_autosave_tick(0.1f, 0);
    osk_save_autosave_set_player(0, 0.25f); /* a quarter of the health left */
    osk_save_autosave_tick(0.1f, 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 0);
    osk_save_autosave_tick(0.1f, 0);
    osk_save_autosave_set_player(0, 0.26f);
    osk_save_autosave_tick(0.1f, 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 1 && areason == OSK_AUTOSAVE_MENU_TIMER);
    /* a load door saves on arrival, with no timer (bSaveOnTravel) */
    CHECK(osk_save_request_autosave(OSK_AUTOSAVE_CELL) == 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 1 && areason == OSK_AUTOSAVE_CELL);
    osk_save_autosave_set_player(0, 1.0f);

    /* Scripted RequestAutoSave / RequestSave */
    CHECK(osk_save_request_autosave(OSK_AUTOSAVE_SCRIPT) == 1);
    CHECK(osk_save_take_autosave_request(&aslot, &areason) == 1 && areason == OSK_AUTOSAVE_SCRIPT);

    /* Cleanup test save files */
    for (int s = 0; s <= OSK_SAVE_SLOT_SETTINGS; s++) {
        osk_save_io_delete(s);
        wait_save_io();
    }
    osk_save_io_shutdown();
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("-> test_reverb_i3dl2_and_bench\n");
    test_reverb_i3dl2_and_bench();
    printf("-> test_soundscape_musc_aspc_water_and_snct\n");
    test_soundscape_musc_aspc_water_and_snct();
    printf("-> test_developer_console\n");
    test_developer_console();
    test_console_names();
    printf("-> test_menus_controls_speech\n");
    test_menus_controls_speech();
    test_menu_formulas();
    test_status_line();
    test_over_world();
    test_other_alphabets();
    printf("-> test_racemenu_chargen_ime\n");
    test_racemenu_chargen_ime();
    printf("-> test_swf_vector_and_morph\n");
    test_swf_vector_and_morph();
    printf("-> test_ini_parser\n");
    test_ini_parser();
    printf("-> test_save_parity\n");
    test_save_parity();

    printf("test_audio_ui_save_parity: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
