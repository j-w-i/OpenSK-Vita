/* Audio runtime: codec-independent maths, streaming ring, and the whole mixer driven synchronously
 * (threaded = 0) plus one threaded smoke run. */
#include "audio/audio.h"
#include "audio/audio_internal.h"
#include "audio/soundscape.h"
#include "audio/mix.h"
#include "audio/stream_ring.h"
#include "audio_fixture.h"
#include "core/mem.h"
#include "core_check.h"
#include "platform/thread.h"

#define NEAR(a, b, e) CHECK(fabs((double)(a) - (double)(b)) <= (e))

static s16 gen_quiet(u32 n, u32 c) { return (s16)((n + c) & 15u); }

static void test_pan_and_attenuation(void)
{
    for (int i = -20; i <= 20; i++) {
        f32 l, r;
        osk_audio_pan_gains((f32)i / 20.0f, &l, &r);
        NEAR(l * l + r * r, 1.0, 1e-5);
    }
    f32 l, r;
    osk_audio_pan_gains(-1.0f, &l, &r);
    NEAR(l, 1, 1e-6);
    NEAR(r, 0, 1e-6);
    osk_audio_pan_gains(0.0f, &l, &r);
    NEAR(l, r, 1e-6);

    OskAttenuation a = { 100.0f, 500.0f, { 100, 60, 30, 10, 0 } };
    NEAR(osk_audio_attenuate(&a, 0), 1.0, 1e-6);
    NEAR(osk_audio_attenuate(&a, 100), 1.0, 1e-6);
    NEAR(osk_audio_attenuate(&a, 200), 0.6, 1e-5);  /* curve point 1 */
    NEAR(osk_audio_attenuate(&a, 250), 0.45, 1e-5); /* halfway between 60 and 30 */
    NEAR(osk_audio_attenuate(&a, 500), 0.0, 1e-6);
    NEAR(osk_audio_attenuate(&a, 9000), 0.0, 1e-6);
    f32 prev = 1.0f;
    for (int d = 0; d <= 600; d += 5) {
        f32 g = osk_audio_attenuate(&a, (f32)d);
        CHECK(g <= prev + 1e-6f);
        prev = g;
    }

    OskAudioListener ls = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }; /* facing +Y: right is +X */
    f32 g, pan;
    const f32 right[3] = { 300, 0, 0 }, left[3] = { -300, 0, 0 }, ahead[3] = { 0, 300, 0 }, close[3] = { 8, 0, 0 };
    osk_audio_spatialize(&ls, right, &a, &g, &pan);
    NEAR(pan, 1, 1e-5);
    NEAR(g, 0.3, 1e-5);
    osk_audio_spatialize(&ls, left, &a, &g, &pan);
    NEAR(pan, -1, 1e-5);
    osk_audio_spatialize(&ls, ahead, &a, &g, &pan);
    NEAR(pan, 0, 1e-5);
    osk_audio_spatialize(&ls, close, &a, &g, &pan);
    CHECK(pan > 0 && pan < 0.1f);
}

static void test_mix_kernels(void)
{
    enum { N = 515 };
    static s16 src[N], out_a[2 * N], out_b[2 * N];
    static s32 a[N], b[N];
    for (int round = 0; round < 50; round++) {
        u32 n = 1 + rnd_below(N);
        for (u32 i = 0; i < n; i++) {
            src[i] = (s16)rnd();
            a[i] = b[i] = (s32)(rnd() % 200000) - 100000;
        }
        s32 g0 = (s32)rnd_below(32768), g1 = (s32)rnd_below(32768);
        osk_mix_add(a, src, n, g0, g1);
        osk_mix_add_scalar(b, src, n, g0, g1);
        CHECK(!memcmp(a, b, n * sizeof *a));
        osk_mix_output(out_a, a, b, n);
        osk_mix_output_scalar(out_b, a, b, n);
        CHECK(!memcmp(out_a, out_b, n * 4));
    }
    /* T-NEON2: negative gains, +/-32768 edges, zero-crossing ramps, extreme s16 samples (shift UB regression). */
    {
        static const s32 edge_gains[][2] = {
            { -32768, -32768 }, { -32768, 32768 }, { 32768, -32768 }, { -16384, 16384 },
            { 32768, 32768 },   { -1, -1 },        { -12345, 23456 }, { 0, -32768 }
        };
        static const u32 lens[] = { 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 63, 64, 65 };
        for (u32 gi = 0; gi < sizeof edge_gains / sizeof edge_gains[0]; gi++) {
            for (u32 li = 0; li < sizeof lens / sizeof lens[0]; li++) {
                u32 n = lens[li];
                for (u32 i = 0; i < n; i++) {
                    src[i] = (i == 0) ? (s16)-32768 : (i == 1) ? (s16)32767 : (s16)rnd();
                    a[i] = b[i] = (s32)(rnd() % 200000) - 100000;
                }
                osk_mix_add(a, src, n, edge_gains[gi][0], edge_gains[gi][1]);
                osk_mix_add_scalar(b, src, n, edge_gains[gi][0], edge_gains[gi][1]);
                CHECK(!memcmp(a, b, n * sizeof *a));
            }
        }
    }
    s32 l[4] = { 40000, -40000, 100, -100 }, r[4] = { 1, 2, 3, 4 };
    s16 o[8];
    osk_mix_output(o, l, r, 4);
    CHECK(o[0] == 32767 && o[2] == -32768 && o[4] == 100 && o[6] == -100 && o[1] == 1 && o[7] == 4);

    s16 s[4] = { 0, 100, 200, 300 }, d[5];
    osk_mix_resample(d, s, 5, 0, 1ull << 31); /* half speed: linear interpolation */
    CHECK(d[0] == 0 && d[1] == 50 && d[2] == 100 && d[3] == 150 && d[4] == 200);
}

typedef struct Src {
    u32 blocks;
} Src;

static int ring_read(void *user, u32 offset, void *dst, u32 bytes)
{
    const Src *s = user;
    CHECK(offset % 8 == 0 && bytes % 8 == 0 && (offset + bytes) / 8 <= s->blocks);
    for (u32 i = 0; i < bytes / 8; i++)
        memset((u8 *)dst + i * 8, (int)(offset / 8 + i), 8);
    return 1;
}

static void test_stream_ring(void)
{
    u8 buf[3 * 24], blk[8];
    Src src = { 7 };
    OskStreamRing r;
    /* loop over blocks [2, 6): 3 blocks per chunk so the wrap lands mid-chunk */
    CHECK(osk_stream_ring_init(&r, buf, 24, 3, 8, 7, 1, 2, 6));
    CHECK(!osk_stream_ring_pop(&r, blk)); /* underrun before the first fill */
    u32 expect = 0;
    for (int i = 0; i < 4000; i++) {
        if (rnd() & 1)
            CHECK(osk_stream_ring_fill(&r, ring_read, &src) >= 0);
        if (osk_stream_ring_pop(&r, blk)) {
            CHECK(blk[0] == expect && blk[7] == expect);
            expect = expect == 5 ? 2 : expect + 1;
        }
    }
    CHECK(!osk_stream_ring_finished(&r));
    /* full ring refuses more */
    while (osk_stream_ring_fill(&r, ring_read, &src) == 1) {
    }
    CHECK(osk_stream_ring_fill(&r, ring_read, &src) == 0);

    CHECK(osk_stream_ring_init(&r, buf, 24, 3, 8, 7, 0, 0, 7));
    u32 got = 0;
    while (!osk_stream_ring_finished(&r)) {
        osk_stream_ring_fill(&r, ring_read, &src);
        while (osk_stream_ring_pop(&r, blk)) {
            CHECK(blk[0] == got);
            got++;
        }
    }
    CHECK(got == 7);
    /* two passes of [2, 6), then on to the end */
    static const u8 order[] = { 0, 1, 2, 3, 4, 5, 2, 3, 4, 5, 6 };
    CHECK(osk_stream_ring_init(&r, buf, 24, 3, 8, 7, 1, 2, 6));
    osk_stream_ring_set_loop_count(&r, 2);
    got = 0;
    while (!osk_stream_ring_finished(&r)) {
        osk_stream_ring_fill(&r, ring_read, &src);
        while (osk_stream_ring_pop(&r, blk)) {
            CHECK(got < sizeof order && blk[0] == order[got]);
            got++;
        }
    }
    CHECK(got == sizeof order);
    CHECK(!osk_stream_ring_init(&r, buf, 4, 3, 8, 7, 0, 0, 7));
}

static s16 gen_dc(u32 i, u32 c) { return 8000; }
static s16 gen_loud(u32 i, u32 c) { return 30000; }
static s16 gen_sine(u32 i, u32 c) { return (s16)(12000.0 * sin((double)i * (c ? 0.031 : 0.05))); }

#define KEY_DC osk_path_key("sound/test/dc.wav")
#define KEY_LOUD osk_path_key("sound/test/loud.wav")
#define KEY_LOOP osk_path_key("sound/test/loop.wav")
#define KEY_LONG osk_path_key("music/test.xwm")

static void write_fixture(const char *path)
{
    static u8 bank[sizeof(OskSoundBankHeader) + sizeof(OskSoundDesc) + 8 + sizeof(OskSoundAlias)];
    OskSoundBankHeader *bh = (OskSoundBankHeader *)bank;
    bh->magic = OSK_SOUND_BANK_MAGIC;
    bh->version = OSK_SOUND_BANK_VERSION;
    bh->header_size = sizeof *bh;
    bh->desc_count = 1;
    bh->desc_offset = sizeof *bh;
    bh->file_count = 1;
    bh->file_offset = (u32)OSK_ALIGN_UP(bh->desc_offset + sizeof(OskSoundDesc), 8u);
    bh->alias_count = 0;
    bh->alias_offset = bh->file_offset + 8;
    OskSoundDesc d = { 0 };
    d.form_id = 0x1234;
    d.edid_hash = osk_sound_name_hash("TSTSound");
    d.file_count = 1;
    d.flags = OSK_SDESC_3D;
    d.min_distance = 100;
    d.max_distance = 1000;
    static const u8 curve[5] = { 100, 80, 60, 30, 0 };
    memcpy(d.curve, curve, 5);
    d.priority = 128;
    memcpy(bank + bh->desc_offset, &d, sizeof d);
    u64 key = KEY_DC;
    memcpy(bank + bh->file_offset, &key, 8);

    FixSound s[5] = {
        fix_sound(KEY_DC, 48000, 1, 4000, 0, 0, gen_dc),
        fix_sound(KEY_LOUD, 48000, 1, 4000, 0, 0, gen_loud),
        fix_sound(KEY_LOOP, 22050, 2, 3000, 700, 2900, gen_sine), /* loop points inside blocks */
        fix_sound(KEY_LONG, 32000, 2, 40000, 0, 0, gen_sine),
        { OSK_SOUND_BANK_KEY, bank, sizeof bank },
    };
    CHECK(fix_write_pak(path, s, 5));
}

static s16 g_out[2 * 512];

static void step(void)
{
    while (osk_audio_pump_io()) {
    }
    osk_audio_render(g_out, 512);
}

static void init_audio(const char *pak, u32 chunk)
{
    OskAudioConfig c = { 0 };
    c.stream_chunk_bytes = chunk;
    c.memory_bytes = 2u << 20;
    CHECK(osk_audio_init(&c) == OSK_OK);
    CHECK(osk_audio_mount(pak) == OSK_OK);
}

static void test_mixer_sum_and_clamp(const char *pak)
{
    init_audio(pak, 1024);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.volume = 0.5f;
    OskVoice a = osk_audio_play(KEY_DC, &p);
    CHECK(a && osk_audio_is_playing(a));
    step();
    double one = 8000.0 * 0.5 * cos(0.78539816339);
    NEAR(g_out[200], one, 16);
    NEAR(g_out[201], one, 16);
    OskVoice b = osk_audio_play(KEY_DC, &p);
    p.pan = 1.0f;
    p.volume = 0.25f;
    OskVoice c = osk_audio_play(KEY_DC, &p);
    step();
    NEAR(g_out[200], 2 * one, 40);                 /* sum of two centred voices */
    NEAR(g_out[201], 2 * one + 8000 * 0.25, 48);   /* third is hard right */
    CHECK(b && c);
    for (int i = 0; i < 10; i++)
        step();
    CHECK(!osk_audio_is_playing(a) && !osk_audio_is_playing(b) && !osk_audio_is_playing(c));
    NEAR(g_out[200], 0, 0);

    osk_audio_default_params(&p);
    for (int i = 0; i < 4; i++)
        osk_audio_play(KEY_LOUD, &p);
    step();
    CHECK(g_out[200] == 32767 && g_out[201] == 32767);

    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.underruns == 0 && st.load_errors == 0 && st.cache_sounds == 2);
    CHECK(osk_audio_play(osk_path_key("nope.wav"), NULL) == 0);
    osk_audio_shutdown();
    CHECK(osk_mem_used(OSK_MEM_AUDIO) == 0);
}

/* H3: clip duration from the payload header (no decode) and the voice life cycle PENDING -> PLAYING -> DONE. */
static void test_duration_and_voice_state(const char *pak)
{
    init_audio(pak, 1024);
    CHECK(osk_audio_clip_duration(osk_path_key("nope.wav")) < 0);
    CHECK(osk_audio_clip_duration(0) < 0);
    NEAR(osk_audio_clip_duration(KEY_DC), 4000.0 / 48000.0, 1e-6);
    NEAR(osk_audio_clip_duration(KEY_LOOP), 3000.0 / 22050.0, 1e-6); /* loops not expanded */
    NEAR(osk_audio_clip_duration(KEY_LONG), 40000.0 / 32000.0, 1e-6);
    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.clip_header_reads == 3);
    NEAR(osk_audio_clip_duration(KEY_LONG), 1.25, 1e-6); /* cached: no new read */
    osk_audio_get_stats(&st);
    CHECK(st.clip_header_reads == 3);

    CHECK(osk_audio_voice_state(0) == OSK_VOICE_NONE);
    OskVoice v = osk_audio_play(KEY_LOUD, NULL);
    CHECK(osk_audio_voice_state(v) == OSK_VOICE_PENDING); /* nothing loaded or mixed yet */
    step();
    CHECK(osk_audio_voice_state(v) == OSK_VOICE_PLAYING);
    /* resident now: answered from the cache */
    NEAR(osk_audio_clip_duration(KEY_LOUD), 4000.0 / 48000.0, 1e-6);
    osk_audio_get_stats(&st);
    CHECK(st.clip_header_reads == 3);
    for (int i = 0; i < 10; i++) /* 4000 frames at 48 kHz = 7.8 grains of 512 */
        step();
    CHECK(osk_audio_voice_state(v) == OSK_VOICE_DONE);
    OskVoice w = osk_audio_play(KEY_DC, NULL);
    step();
    osk_audio_stop(w, 0.0f);
    step();
    CHECK(osk_audio_voice_state(w) == OSK_VOICE_DONE);
    CHECK(osk_audio_voice_state(v) == OSK_VOICE_DONE); /* old handle stays DONE after slot reuse */
    /* issue 4 lip sync: a voice-category voice's peak before its volume (DC 8000), 0 for other categories / done */
    OskPlayParams vp;
    osk_audio_default_params(&vp);
    vp.category = OSK_SCAT_VOICE;
    vp.volume = 0.3f;
    OskVoice lv = osk_audio_play(KEY_DC, &vp), sv = osk_audio_play(KEY_DC, NULL);
    CHECK(osk_audio_voice_level(lv) == 0.0f); /* not mixed yet */
    step();
    NEAR(osk_audio_voice_level(lv), 8000.0 / 32767.0, 0.01);
    CHECK(osk_audio_voice_level(sv) == 0.0f);
    for (int i = 0; i < 10; i++)
        step();
    CHECK(osk_audio_voice_level(lv) == 0.0f);
    CHECK(osk_audio_voice_level(0) == 0.0f);
    osk_audio_set_master_volume(0.0f); /* muted: the mouth still follows the line */
    lv = osk_audio_play(KEY_DC, &vp);
    step();
    NEAR(osk_audio_voice_level(lv), 8000.0 / 32767.0, 0.01);
    for (int i = 0; i < 10; i++)
        step();
    osk_audio_set_master_volume(1.0f);
    osk_audio_shutdown();
    CHECK(osk_audio_clip_duration(KEY_DC) < 0); /* no audio state */
}

/* Renders `grains` buffers of one voice. */
static void capture(const char *pak, u32 chunk, int stream, f32 pitch, s16 *dst, u32 grains)
{
    init_audio(pak, chunk);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.stream = (u8)stream;
    p.pitch = pitch;
    OskVoice v = osk_audio_play(KEY_LOOP, &p);
    CHECK(v);
    for (u32 i = 0; i < grains; i++) {
        step();
        memcpy(dst + i * 1024, g_out, sizeof g_out);
    }
    CHECK(osk_audio_is_playing(v)); /* loops forever */
    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.underruns == 0 && st.load_errors == 0);
    osk_audio_shutdown();
}

static void test_stream_matches_resident(const char *pak)
{
    enum { G = 80 }; /* ~0.85 s: several passes of the 2200-frame loop */
    static s16 resident[G * 1024], streamed[G * 1024];
    const f32 pitches[3] = { 1.0f, 1.37f, 3.9f };
    const u32 chunks[3] = { 1024, 1536, 8192 };
    for (int k = 0; k < 3; k++) {
        capture(pak, 4096, 0, pitches[k], resident, G);
        capture(pak, chunks[k], 1, pitches[k], streamed, k == 2 ? 20 : G);
        CHECK(!memcmp(resident, streamed, (k == 2 ? 20u : G) * 1024 * sizeof(s16)));
    }
    int nonzero = 0;
    for (u32 i = G * 1024 - 1024; i < G * 1024; i++)
        nonzero += resident[i] != 0;
    CHECK(nonzero > 500); /* still sounding at the end */
}

static void test_voices_music_descriptors(const char *pak)
{
    init_audio(pak, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    OskVoice v[OSK_AUDIO_VOICES];
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        CHECK((v[i] = osk_audio_play(KEY_DC, &p)) != 0);
    step();
    p.priority = 10;
    CHECK(!osk_audio_play(KEY_DC, &p)); /* nothing less important to steal */
    p.priority = 200;
    OskVoice hi = osk_audio_play(KEY_DC, &p);
    CHECK(hi);
    step();
    u32 alive = 0;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        alive += osk_audio_is_playing(v[i]) != 0;
    CHECK(alive == OSK_AUDIO_VOICES - 1 && osk_audio_is_playing(hi));
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        osk_audio_stop(v[i], 0);
    osk_audio_stop(hi, 0);
    step();
    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.active_voices == 0 && st.stolen_voices == 1);

    /* music crossfade */
    OskVoice m1 = osk_audio_music_play(KEY_LONG, 0.0f, 1);
    CHECK(m1);
    for (int i = 0; i < 4; i++)
        step();
    CHECK(osk_audio_music_play(KEY_LONG, 1.0f, 1) == m1);
    OskVoice m2 = osk_audio_music_play(KEY_LOOP, 0.1f, 1);
    CHECK(m2 && m2 != m1);
    step();
    CHECK(osk_audio_is_playing(m1) && osk_audio_is_playing(m2));
    for (int i = 0; i < 20; i++)
        step();
    CHECK(!osk_audio_is_playing(m1) && osk_audio_is_playing(m2));
    osk_audio_music_stop(0);
    step();
    step();
    osk_audio_get_stats(&st);
    CHECK(st.active_voices == 0 && st.active_streams == 0 && st.underruns == 0);

    /* pause freezes position, positional voices follow the listener */
    const OskSoundDesc *d = osk_audio_find_desc(0x1234);
    CHECK(d && d == osk_audio_find_desc_by_name("tstsound") && !osk_audio_find_desc(0x9999));
    const f32 far[3] = { 5000, 0, 0 }, right[3] = { 300, 0, 0 };
    CHECK(!osk_audio_play_desc(d, far, 1.0f)); /* one-shot out of range is not started */
    OskVoice pos = osk_audio_play_desc(d, right, 1.0f);
    CHECK(pos);
    step();
    CHECK(abs(g_out[200]) < 300 && g_out[201] > 1000);
    osk_audio_set_paused(1u << OSK_SCAT_SFX);
    for (int i = 0; i < 20; i++)
        step();
    CHECK(g_out[201] == 0 && osk_audio_is_playing(pos));
    osk_audio_set_paused(0);
    OskAudioListener turned = { { 0, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 } }; /* now on the left */
    osk_audio_update(&turned);
    step();
    step();
    CHECK(g_out[200] > 1000 && abs(g_out[201]) < 300);
    osk_audio_set_category_volume(OSK_SCAT_SFX, 0.0f);
    step();
    step();
    CHECK(g_out[200] == 0 && g_out[201] == 0);
    /* a fading stop of a paused voice must not strand it */
    osk_audio_set_paused(1u << OSK_SCAT_SFX);
    osk_audio_stop(pos, 2.0f);
    step();
    CHECK(!osk_audio_is_playing(pos));
    osk_audio_shutdown();
}

static void test_threaded(const char *pak)
{
    OskAudioConfig c = { 0 };
    c.threaded = 1;
    CHECK(osk_audio_init(&c) == OSK_OK);
    CHECK(osk_audio_mount(pak) == OSK_OK);
    for (int i = 0; i < 40; i++) {
        osk_audio_play(i & 1 ? KEY_DC : KEY_LOOP, NULL);
        if (i % 10 == 0)
            osk_audio_music_play(i % 20 ? KEY_LONG : KEY_LOOP, 0.05f, 1);
        osk_audio_update(NULL);
        osk_thread_sleep_us(5000);
    }
    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.grains > 5 && st.load_errors == 0 && st.device_errors == 0);
    osk_audio_shutdown();
}

static f32 test_occ_cb(void *u, const f32 l[3], const f32 e[3])
{
    (void)l; (void)e;
    return *(const f32 *)u;
}

static void test_parity_spatial_reverb_doppler(void)
{
    /* Doppler pitch: approaching > 1.0, receding < 1.0, stationary == 1.0 */
    const f32 lp[3] = { 0, 0, 0 }, ep[3] = { 1000, 0, 0 };
    const f32 zero[3] = { 0, 0, 0 };
    const f32 toward[3] = { -4000, 0, 0 }, away[3] = { 4000, 0, 0 };
    CHECK(fabsf(osk_audio_doppler_pitch(lp, zero, ep, zero, 1.0f) - 1.0f) < 1e-4f);
    CHECK(osk_audio_doppler_pitch(lp, zero, ep, toward, 1.0f) > 1.15f);
    CHECK(osk_audio_doppler_pitch(lp, zero, ep, away, 1.0f) < 0.88f);
    /* Occlusion gain & low-pass smoothing */
    CHECK(fabsf(osk_audio_occlusion_gain(0.0f) - 1.0f) < 1e-4f);
    CHECK(osk_audio_occlusion_gain(1.0f) < 0.4f);
    CHECK(fabsf(osk_audio_occlusion_lpf(0.0f) - 1.0f) < 1e-4f);
    CHECK(osk_audio_occlusion_lpf(1.0f) < 0.2f);
    /* Heavy / Light / Bare armor footstep names */
    CHECK(strcmp(osk_soundscape_armor_footstep_name(OSK_FOOT_HEAVY, 0), "FSTArmorHeavyWalk") == 0);
    CHECK(strcmp(osk_soundscape_armor_footstep_name(OSK_FOOT_HEAVY, 1), "FSTArmorHeavyRun") == 0);
    CHECK(strcmp(osk_soundscape_armor_footstep_name(OSK_FOOT_LIGHT, 2), "FSTArmorLightSneak") == 0);
    CHECK(osk_soundscape_armor_footstep_name(OSK_FOOT_BARE, 0) == NULL);
    /* Runtime reverb & occlusion hooks */
    OskAudioConfig cfg = { 0 };
    cfg.threaded = 0;
    CHECK(osk_audio_init(&cfg) == OSK_OK);
    OskAudioReverb r = { 0.3f, 0.5f, 0.4f, 30.0f }, got = { 0 };
    osk_audio_set_reverb(&r);
    osk_audio_get_reverb(&got);
    CHECK(fabsf(got.wet - 0.3f) < 1e-4f && fabsf(got.decay - 0.5f) < 1e-4f);
    f32 occ_val = 0.8f;
    osk_audio_set_occlusion_fn(test_occ_cb, &occ_val);
    osk_audio_set_listener_velocity(away);
    osk_audio_render(g_out, 512);
    osk_audio_set_occlusion_fn(NULL, NULL);
    osk_audio_set_reverb(NULL);
    osk_audio_shutdown();
}

/* Issue #19: indoors the reverb took the buses as Q15 (they are s16), so it fed itself on the sign bit alone and
 * added its wet signal 32768 times too loud: a crackle, then the output stuck on the rail and everything silent. */
static s32 render_peak(int grains)
{
    s32 peak = 0;
    for (int g = 0; g < grains; g++) {
        step();
        for (u32 i = 0; i < 2 * 512; i++)
            if (abs(g_out[i]) > peak)
                peak = abs(g_out[i]);
    }
    return peak;
}

static void test_interior_reverb_level(const char *pak)
{
    static const OskAudioReverb rooms[] = {
        /* the soundscape's room for interiors without an acoustic space */
        { .wet = 0.28f, .decay = 0.45f, .damping = 0.35f, .delay_ms = 32.0f, .early_wet = 0.14f,
          .early_delay_ms = 14.0f, .diffusion = 0.65f, .density = 0.75f },
        /* longest tail the runtime allows (Skyrim's large stone halls) */
        { .wet = 0.374f, .decay = 0.92f, .damping = 0.30f, .delay_ms = 59.0f, .early_wet = 0.197f,
          .early_delay_ms = 20.0f, .diffusion = 1.0f, .density = 1.0f },
    };
    for (u32 r = 0; r < sizeof rooms / sizeof rooms[0]; r++) {
        init_audio(pak, 1024);
        OskPlayParams p;
        osk_audio_default_params(&p);
        p.volume = 0.25f;
        OskVoice v = osk_audio_play(KEY_LOOP, &p);
        const s32 dry = render_peak(50);
        CHECK(dry > 1500 && dry < 4000);

        osk_audio_set_reverb(&rooms[r]);
        const s32 wet = render_peak(200);
        CHECK(wet > dry + dry / 20); /* the room is heard ... */
        CHECK(wet < dry * 4);        /* ... over the source, not instead of it */

        osk_audio_stop(v, 0.0f);
        CHECK(render_peak(1) > 50); /* rings on after the source */
        render_peak(300);
        CHECK(render_peak(20) <= 16); /* and dies away */

        /* music skips the room and must still come through it */
        p.category = OSK_SCAT_MUSIC;
        CHECK(osk_audio_play(KEY_LOOP, &p));
        NEAR(render_peak(50), dry, 32);
        osk_audio_shutdown();
    }

    /* Full-scale input: may clip, must recover. */
    init_audio(pak, 1024);
    const OskAudioReverb most = { .wet = 1.0f, .decay = 0.92f, .delay_ms = 20.0f, .early_wet = 1.0f,
                                  .early_delay_ms = 10.0f, .diffusion = 1.0f, .density = 1.0f };
    osk_audio_set_reverb(&most);
    for (int i = 0; i < 8; i++)
        CHECK(osk_audio_play(KEY_LOUD, NULL));
    render_peak(400);
    CHECK(render_peak(20) <= 32);
    osk_audio_shutdown();
}

static void test_soundscape_landing_fades_and_ducking(const char *pak)
{
    init_audio(pak, 4096);
    /* Build minimal synthetic OSSC table with 1 interior cell, 1 exterior cell, and 1 footstep row (0x1234). */
    static _Alignas(8) u8 tbl[2048];
    memset(tbl, 0, sizeof tbl);
    OskSscCell cells[2] = {
        { .form_id = 0x5555, .world = 0, .music_type = OSK_SSC_NONE },
        { .form_id = 0x5556, .world = 0x3C, .grid_x = 0, .grid_y = 0, .music_type = OSK_SSC_NONE },
    };
    OskSscFootstep fs[1] = { { 0, 0x1234, 0x1234, 0x1234 } };
    OskSscHeader h = { 0 };
    h.magic = OSK_SSC_MAGIC;
    h.version = OSK_SSC_VERSION;
    h.header_size = sizeof h;
    h.world_music_type[0] = 0x3C;
    h.world_music_type[1] = OSK_SSC_NONE;
    u32 off = (sizeof h + 7u) & ~7u;
    h.sec[OSK_SSC_SEC_CELLS].offset = off;
    h.sec[OSK_SSC_SEC_CELLS].count = 2;
    memcpy(tbl + off, cells, sizeof cells);
    off = (off + (u32)sizeof cells + 7u) & ~7u;
    h.sec[OSK_SSC_SEC_FOOTSTEPS].offset = off;
    h.sec[OSK_SSC_SEC_FOOTSTEPS].count = 1;
    memcpy(tbl + off, fs, sizeof fs);
    off = (off + (u32)sizeof fs + 7u) & ~7u;
    memcpy(tbl, &h, sizeof h);
    CHECK(osk_soundscape_init_table(tbl, off) == OSK_OK);

    OskAudioListener ls = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    OskSoundscapeInput in;
    memset(&in, 0, sizeof in);
    in.dt = 1.0f / 60.0f;
    in.listener = &ls;
    in.world_form_id = 0x3C;
    in.player_active = 1;
    in.grounded = 1;

    /* 1. Landing sound triggers via in.landed + in.land_vz even when player_vel[2] was already zeroed! */
    osk_soundscape_update(&in);
    OskSoundscapeStats st;
    osk_soundscape_get_stats(&st);
    CHECK(st.footsteps == 0 && st.hard_landings == 0);
    in.landed = 1;
    in.land_vz = -250.0f; /* normal landing (< -150, > -500) */
    in.player_vel[2] = 0.0f;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(st.footsteps == 1 && st.hard_landings == 0);

    /* Hard landing (-land_vz >= 500.0) triggers boosted hard landing */
    in.landed = 1;
    in.land_vz = -600.0f;
    osk_soundscape_update(&in);
    osk_soundscape_get_stats(&st);
    CHECK(st.footsteps == 2 && st.hard_landings == 1);
    in.landed = 0;
    in.land_vz = 0.0f;

    /* 2. Interior ASPC reverb smooth ramp: 3.0s in / 8.0s out */
    in.world_form_id = 0;
    in.interior_cell = 0x5555;
    in.dt = 0.1f;
    for (int i = 0; i < 15; i++) { osk_soundscape_update(&in); step(); } /* 1.5s -> ~0.5 */
    osk_soundscape_get_stats(&st);
    OskAudioReverb rev = { 0 };
    osk_audio_get_reverb(&rev);
    NEAR(st.reverb_fade, 0.5f, 0.05f);
    NEAR(rev.wet, 0.14f, 0.02f);
    for (int i = 0; i < 20; i++) { osk_soundscape_update(&in); step(); } /* 3.5s -> 1.0 */
    osk_soundscape_get_stats(&st);
    osk_audio_get_reverb(&rev);
    NEAR(st.reverb_fade, 1.0f, 1e-4f);
    NEAR(rev.wet, 0.28f, 1e-3f);
    /* Exit to exterior: ramps out over 8.0s */
    in.world_form_id = 0x3C;
    for (int i = 0; i < 40; i++) { osk_soundscape_update(&in); step(); } /* 4.0s -> ~0.5 */
    osk_soundscape_get_stats(&st);
    NEAR(st.reverb_fade, 0.5f, 0.05f);
    for (int i = 0; i < 45; i++) { osk_soundscape_update(&in); step(); } /* 8.5s -> 0.0 */
    osk_soundscape_get_stats(&st);
    osk_audio_get_reverb(&rev);
    NEAR(st.reverb_fade, 0.0f, 1e-4f);
    NEAR(rev.wet, 0.0f, 1e-4f);

    /* 3. Water fade (3.0s in / 5.0s out), menu fade (0.5s / 0.5s), dialogue ducking (1.0s in / 1.5s out) */
    in.underwater = 1;
    in.in_menu = 1;
    in.in_dialogue = 1;
    for (int i = 0; i < 15; i++) { osk_soundscape_update(&in); step(); } /* 1.5s */
    osk_soundscape_get_stats(&st);
    NEAR(st.water_fade, 0.5f, 0.05f);
    NEAR(st.menu_fade, 1.0f, 1e-4f);
    NEAR(st.duck_fade, 1.0f, 1e-4f);

    /* Dialogue ducks SFX but leaves VOICE unducked when not in menu */
    in.underwater = 0;
    in.in_menu = 0;
    for (int i = 0; i < 60; i++) { osk_soundscape_update(&in); step(); } /* 6.0s -> water & menu back to 0, dialogue stays 1 */
    osk_soundscape_get_stats(&st);
    NEAR(st.water_fade, 0.0f, 1e-4f);
    NEAR(st.menu_fade, 0.0f, 1e-4f);
    NEAR(st.duck_fade, 1.0f, 1e-4f);

    OskPlayParams psfx, pvoc;
    osk_audio_default_params(&psfx);
    psfx.category = OSK_SCAT_SFX;
    OskVoice vsfx = osk_audio_play(KEY_DC, &psfx);
    CHECK(vsfx != 0);
    step();
    s16 ducked_sfx = g_out[200];
    osk_audio_stop(vsfx, 0.0f);
    step();

    osk_audio_default_params(&pvoc);
    pvoc.category = OSK_SCAT_VOICE;
    OskVoice vvoc = osk_audio_play(KEY_DC, &pvoc);
    CHECK(vvoc != 0);
    step();
    s16 unducked_voc = g_out[200];
    osk_audio_stop(vvoc, 0.0f);
    step();
    CHECK(ducked_sfx > 0 && unducked_voc > ducked_sfx * 2); /* SFX ducked to ~0.35x while VOICE is 1.0x */

    /* End dialogue: duck fades out over 1.5s (at 0.75s ~0.5) */
    in.in_dialogue = 0;
    in.dt = 0.05f;
    for (int i = 0; i < 15; i++) { osk_soundscape_update(&in); step(); } /* 0.75s */
    osk_soundscape_get_stats(&st);
    NEAR(st.duck_fade, 0.5f, 0.05f);

    /* 4. Asymmetric music crossfade (osk_audio_music_play_ex): slow fade-out outlives fast fade-in */
    OskVoice m1 = osk_audio_music_play_ex(KEY_LONG, 0.0f, 0.0f, 1);
    CHECK(m1);
    for (int i = 0; i < 4; i++) step();
    OskVoice m2 = osk_audio_music_play_ex(KEY_LOOP, 0.02f, 0.5f, 1);
    CHECK(m2 && m2 != m1);
    for (int i = 0; i < 10; i++) step(); /* ~0.1s: m2 faded in, m1 still fading out (0.5s) */
    CHECK(osk_audio_is_playing(m1) && osk_audio_is_playing(m2));
    for (int i = 0; i < 50; i++) step(); /* ~0.6s: m1 finished fading out */
    CHECK(!osk_audio_is_playing(m1) && osk_audio_is_playing(m2));

    osk_soundscape_shutdown();
    osk_audio_shutdown();
}

/* Largest step between neighbouring output frames, carried across grains. */
static s16 g_prev[2];
static s32 render_jump(int grains)
{
    s32 jump = 0;
    for (int g = 0; g < grains; g++) {
        step();
        for (u32 i = 0; i < 512; i++)
            for (u32 c = 0; c < 2; c++) {
                const s32 d = abs(g_out[2 * i + c] - g_prev[c]);
                if (d > jump)
                    jump = d;
                g_prev[c] = g_out[2 * i + c];
            }
    }
    return jump;
}

/* A voice cut mid-wave (stop without a fade, theft, pause) must glide to 0, not jump there. */
static void test_cuts_do_not_click(const char *pak)
{
    init_audio(pak, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    OskVoice v = osk_audio_play(KEY_DC, &p); /* about 5657 per channel */
    render_jump(3);
    CHECK(g_prev[0] > 5000);
    osk_audio_stop(v, 0.0f);
    CHECK(render_jump(4) < 200);
    CHECK(!osk_audio_is_playing(v) && g_prev[0] == 0 && g_prev[1] == 0);

    v = osk_audio_play(KEY_DC, &p);
    render_jump(3);
    osk_audio_set_paused(1u << OSK_SCAT_SFX);
    CHECK(render_jump(4) < 200);
    CHECK(g_prev[0] == 0);
    osk_audio_set_paused(0);
    CHECK(render_jump(3) < 200); /* and ramps in again */
    CHECK(g_prev[0] > 5000);
    osk_audio_stop(v, 0.0f);
    render_jump(4);

    /* stolen: all slots hold quiet loops but one, the silent newcomer takes the loud, least important one */
    OskVoice loud = 0;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++) {
        p.volume = i ? 0.0f : 1.0f;
        p.priority = i ? 200 : 100;
        v = osk_audio_play(KEY_DC, &p);
        CHECK(v);
        if (!i)
            loud = v;
    }
    render_jump(3);
    p.volume = 0.0f;
    p.priority = 150;
    CHECK(osk_audio_play(KEY_DC, &p));
    CHECK(render_jump(4) < 200);
    CHECK(!osk_audio_is_playing(loud) && g_prev[0] == 0);
    osk_audio_shutdown();
}

/* A door closing: the low-pass must take over from the level the signal has. */
static void test_occlusion_does_not_click(const char *pak)
{
    init_audio(pak, 4096);
    f32 occ = 0.0f;
    osk_audio_set_occlusion_fn(test_occ_cb, &occ);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    p.positional = 1;
    p.pos[1] = 100.0f;
    CHECK(osk_audio_play(KEY_DC, &p));
    render_jump(3);
    const s32 open_level = g_prev[0];
    CHECK(open_level > 5000);
    for (int i = 0; i < 6; i++) {
        occ = i & 1 ? 0.0f : 1.0f;
        osk_audio_update(NULL);
        CHECK(render_jump(3) < 200);
    }
    NEAR(g_prev[0], open_level, 8);
    osk_audio_shutdown();
}

static s16 gen_left(u32 i, u32 c) { return c ? 0 : 10000; }

/* A stereo sound off to the right still carries what was recorded on its left channel. */
static void test_panned_stereo_keeps_both_channels(void)
{
    const char *tmp = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/osk_audio_left.osk", tmp ? tmp : ".");
    FixSound s = fix_sound(KEY_LONG, 48000, 2, 8000, 0, 0, gen_left);
    CHECK(fix_write_pak(path, &s, 1));
    init_audio(path, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    OskVoice v = osk_audio_play(KEY_LONG, &p);
    render_peak(2);
    NEAR(g_out[200], 10000, 60); /* centred: untouched */
    NEAR(g_out[201], 0, 60);
    osk_audio_stop(v, 0.0f);
    p.pan = 1.0f;
    CHECK(osk_audio_play(KEY_LONG, &p));
    render_peak(4);
    NEAR(g_out[200], 0, 60);
    NEAR(g_out[201], 5000, 60);
    osk_audio_shutdown();
    remove(path);
}

/* Commands that find the queue full are sent again, not lost. */
static void test_full_queue_loses_nothing(const char *pak)
{
    init_audio(pak, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    OskVoice v = osk_audio_play(KEY_DC, &p), w = osk_audio_play(KEY_DC, &p);
    const OskAudioReverb room = { .wet = 0.5f, .decay = 0.5f, .delay_ms = 30.0f, .early_wet = 0.2f };
    osk_audio_set_reverb(&room);
    step();
    for (int i = 0; i < 600; i++)
        osk_audio_set_pitch(w, i & 1 ? 1.0f : 1.5f);
    osk_audio_stop(v, 0.0f);
    osk_audio_set_reverb(NULL);
    osk_audio_set_paused(1u << OSK_SCAT_SFX);
    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.dropped_commands > 3);
    step();
    CHECK(osk_audio_is_playing(v)); /* the stop did not fit */
    osk_audio_update(NULL);
    render_peak(4);
    CHECK(!osk_audio_is_playing(v) && osk_audio_is_playing(w));
    CHECK(render_peak(2) == 0); /* paused, and no reverb left over */
    osk_audio_shutdown();
}

/* An old room's last sounds must not come back in the next one, and changing rooms must not jump. */
static void test_reverb_room_changes(const char *pak)
{
    init_audio(pak, 4096);
    OskAudioReverb room = { .wet = 0.5f, .decay = 0.6f, .delay_ms = 60.0f, .early_wet = 0.4f, .early_delay_ms = 40.0f };
    osk_audio_set_reverb(&room);
    OskVoice v = osk_audio_play(KEY_LOUD, NULL);
    render_peak(3);
    osk_audio_stop(v, 0.0f);
    osk_audio_set_reverb(NULL);
    render_peak(6);
    CHECK(render_peak(20) == 0);
    osk_audio_set_reverb(&room);
    CHECK(render_peak(20) == 0);

    /* steady signal, then a room with other delays and feedback at the same wet level */
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    p.volume = 0.2f;
    p.category = OSK_SCAT_SFX;
    CHECK(osk_audio_play(KEY_LOOP, &p));
    render_jump(60);
    const s32 steady = render_jump(60);
    for (int i = 0; i < 10; i++) {
        room.delay_ms = i & 1 ? 60.0f : 17.0f;
        room.early_delay_ms = i & 1 ? 40.0f : 6.0f;
        osk_audio_set_reverb(&room);
        CHECK(render_jump(6) < steady * 2);
    }
    osk_audio_shutdown();

    /* Both wet products at full scale: their sum used to overflow 32 bits and flip the sign. */
    init_audio(pak, 4096);
    const OskAudioReverb most = { .wet = 1.0f, .decay = 0.92f, .delay_ms = 20.0f, .early_wet = 1.0f,
                                  .early_delay_ms = 10.0f, .diffusion = 1.0f, .density = 1.0f };
    osk_audio_set_reverb(&most);
    osk_audio_default_params(&p);
    p.loop = 1;
    for (int i = 0; i < 4; i++)
        CHECK(osk_audio_play(KEY_LOUD, &p));
    render_peak(60);
    for (int g = 0; g < 20; g++) {
        step();
        for (u32 i = 0; i < 2 * 512; i++)
            CHECK(g_out[i] == 32767); /* a positive signal stays on the positive rail */
    }
    osk_audio_shutdown();
}

static s16 gen_sections(u32 i, u32 c) { return i < 4000 ? 2000 : i < 12000 ? 8000 : 16000; }

/* MUST LNAM with a finite count: intro, N passes of the loop, then the outro; streamed like from memory. */
static void test_finite_loop_reaches_outro(void)
{
    const char *tmp = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof path, "%s/osk_audio_outro.osk", tmp ? tmp : ".");
    FixSound s = fix_sound(KEY_LONG, 48000, 1, 20000, 0, 0, gen_sections);
    CHECK(fix_write_pak(path, &s, 1));
    static s16 got[2][90 * 512];
    for (int streamed = 0; streamed < 2; streamed++) {
        init_audio(path, 1024);
        OskPlayParams p;
        osk_audio_default_params(&p);
        p.stream = (u8)streamed;
        p.loop = 1;
        p.loop_start_sec = 5000.0f / 48000.0f;
        p.loop_end_sec = 11000.0f / 48000.0f;
        p.loop_count = 3;
        OskVoice v = osk_audio_play(KEY_LONG, &p);
        CHECK(v);
        u32 frames = 0, outro = 0;
        for (int g = 0; g < 90; g++) {
            step();
            for (u32 i = 0; i < 512; i++) {
                got[streamed][g * 512 + i] = g_out[2 * i];
                frames += g_out[2 * i] > 700;
                outro += g_out[2 * i] > 9000;
            }
        }
        NEAR(frames, 20000 + 2 * 6000, 80);
        NEAR(outro, 8000, 80);
        CHECK(!osk_audio_is_playing(v));
        osk_audio_shutdown();
    }
    CHECK(!memcmp(got[0], got[1], sizeof got[0]));
    remove(path);
}

/* All stream slots taken: a long voice line still plays (from memory); music is refused. */
static void test_streams_busy_fallback(const char *pak)
{
    init_audio(pak, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    p.stream = 1;
    p.volume = 0.0f;
    OskAudioStats st;
    do {
        CHECK(osk_audio_play(KEY_LONG, &p));
        osk_audio_get_stats(&st);
    } while (st.active_streams < 6);
    p.volume = 1.0f;
    p.category = OSK_SCAT_VOICE;
    p.loop = 0;
    OskVoice line = osk_audio_play(KEY_LONG, &p);
    CHECK(line);
    CHECK(render_peak(3) > 4000 && osk_audio_voice_state(line) == OSK_VOICE_PLAYING);
    p.category = OSK_SCAT_MUSIC;
    CHECK(!osk_audio_play(KEY_LONG, &p));
    osk_audio_shutdown();
}

/* One bad position (NaN) must not silence a voice for good. */
static void test_nan_position_recovers(const char *pak)
{
    init_audio(pak, 4096);
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    p.positional = 1;
    p.pos[1] = 100.0f;
    OskVoice v = osk_audio_play(KEY_DC, &p);
    render_peak(2);
    const f32 bad[3] = { NAN, 0, 0 }, good[3] = { 0, 100, 0 };
    osk_audio_set_position(v, bad);
    osk_audio_update(NULL);
    render_peak(3);
    CHECK(render_peak(2) == 0);
    osk_audio_set_position(v, good);
    osk_audio_update(NULL);
    render_peak(2);
    CHECK(render_peak(2) > 5000);
    osk_audio_shutdown();
}

/* Leaving a river: its sound fades out where the water is, not on top of the player. */
static void test_water_bed_stays_at_the_water(const char *pak)
{
    init_audio(pak, 4096);
    static _Alignas(8) u8 tbl[1024];
    memset(tbl, 0, sizeof tbl);
    OskSscHeader *h = (OskSscHeader *)tbl;
    h->magic = OSK_SSC_MAGIC;
    h->version = OSK_SSC_VERSION;
    h->header_size = sizeof *h;
    h->world_music_type[0] = 0x3C;
    h->world_music_type[1] = OSK_SSC_NONE;
    const u32 ext = (u32)OSK_ALIGN_UP(sizeof *h, 8u), water = ext + (u32)sizeof(OskSscExtHeader);
    h->reserved[0] = ext;
    h->reserved[1] = OSK_SSC_EXT_MAGIC;
    h->reserved[2] = (u32)sizeof(OskSscExtHeader) + (u32)sizeof(OskSscWaterSound);
    OskSscExtHeader *eh = (OskSscExtHeader *)(tbl + ext);
    eh->magic = OSK_SSC_EXT_MAGIC;
    eh->version = OSK_SSC_EXT_VERSION;
    eh->header_size = sizeof *eh;
    eh->sec[OSK_SSC_EXT_WATER_SOUNDS].offset = water;
    eh->sec[OSK_SSC_EXT_WATER_SOUNDS].count = 1;
    const OskSscWaterSound ws = { 0x77, 0x1234 };
    memcpy(tbl + water, &ws, sizeof ws);
    CHECK(osk_soundscape_init_table(tbl, water + (u32)sizeof ws) == OSK_OK);

    OskAudioListener ls = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    OskSoundscapeInput in;
    memset(&in, 0, sizeof in);
    in.dt = 1.0f / 60.0f;
    in.listener = &ls;
    in.world_form_id = 0x3C;
    const OskWaterAudioPoint river = { .pos = { 0, 200, 0 }, .radius = 1000, .water_form_id = 0x77 };
    osk_soundscape_set_water_points(&river, 1);
    for (int i = 0; i < 300; i++) {
        osk_audio_update(&ls);
        osk_soundscape_update(&in);
        step();
    }
    OskSoundscapeStats st;
    osk_soundscape_get_stats(&st);
    CHECK(st.beds_active == 1);
    for (int gone = 0; gone < 2; gone++) { /* out of its range; then no water near at all */
        ls.pos[1] = -900.0f; /* 1100 from the water: past the sound's 1000 */
        if (gone)
            osk_soundscape_set_water_points(NULL, 0);
        s32 peak = 0;
        for (int i = 0; i < 60; i++) {
            osk_audio_update(&ls);
            osk_soundscape_update(&in);
            const s32 k = render_peak(1);
            if (i > 3 && k > peak)
                peak = k;
        }
        CHECK(peak < 50);
    }
    osk_audio_shutdown();
}

/* Issue #19 regression soak: cycle extreme and Skyrim-like interior REVB presets (small room, Helgen Keep corridor,
 * large hall, cavernous dungeon, exterior dry) with loud full-scale impulses; verify zero NaN, zero DC rail lockup,
 * and zero silence bug across rapid room transitions. */
static void test_reverb_all_presets_soak(const char *pak)
{
    init_audio(pak, 4096);
    static const OskSscReverb presets[] = {
        { 0x101, 1800, 5000, -10, -4,  -6,  -2,  65, 20, 35,  80,  80, 0, {0, 0}, "HelgenKeepCorridor" },
        { 0x102, 3800, 5000,  -4, -2,  -3,   1,  85, 35, 55,  95,  95, 0, {0, 0}, "LargeCavern" },
        { 0x103,  600, 5000, -20, -8,  -9,  -8,  40,  8, 15,  50,  50, 0, {0, 0}, "SmallTavernRoom" },
        { 0x104, 8000, 5000,   0,  0,  10,  20, 200, 60, 99, 100, 100, 0, {0, 0}, "ExtremeCornerCase" },
    };
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.loop = 1;
    p.volume = 0.85f;
    OskVoice v = osk_audio_play(KEY_LOOP, &p);
    CHECK(v);
    for (u32 k = 0; k < sizeof(presets) / sizeof(presets[0]); k++) {
        osk_audio_set_reverb_ssc(&presets[k], 0.05f);
        s32 peak = 0;
        s64 sum = 0;
        for (int g = 0; g < 40; g++) {
            step();
            for (int i = 0; i < 1024; i++) {
                s32 s = g_out[i];
                if (s < 0) s = -s;
                if (s > peak) peak = s;
                sum += g_out[i];
            }
        }
        /* Must still be producing clean non-silent audio without DC rail lockup */
        CHECK(peak > 1000);
        CHECK(peak <= 32767);
        s64 mean_dc = sum / (40LL * 1024LL);
        CHECK(mean_dc > -4000 && mean_dc < 4000);
        /* Rapid transition back to outdoors dry (NULL) and ensure audio stays alive */
        osk_audio_set_reverb_ssc(NULL, 0.05f);
        s32 dry_peak = render_peak(15);
        CHECK(dry_peak > 1000 && dry_peak <= 32767);
    }
    osk_audio_stop(v, 0);
    step();
    osk_audio_shutdown();
}

/* The table of contents is read in pieces and kept short (16 bytes an entry): a pak of a few thousand lines, more than
 * two pieces and not a whole number of them, gives every line back by its key, and nothing for a key it lacks. */
static void test_big_table_of_contents(const char *pak)
{
    enum { N = 2500 };
    static FixSound s[N];
    for (u32 i = 0; i < N; i++)
        s[i] = fix_sound(1000u + (u64)i * 0x100000001ull, 22050, 1, 64u + i % 7u, 0, 0, gen_quiet);
    CHECK(fix_write_pak(pak, s, N));
    OskAudioConfig c = { 0 };
    c.threaded = 0;
    CHECK(osk_audio_init(&c) == OSK_OK);
    CHECK(osk_audio_mount(pak) == OSK_OK);
    for (u32 i = 0; i < N; i++) {
        const u64 key = 1000u + (u64)i * 0x100000001ull;
        NEAR(osk_audio_clip_duration(key), (64u + i % 7u) / 22050.0, 1e-6);
        CHECK(osk_audio_clip_duration(key + 1) <= 0.f);
    }
    osk_audio_shutdown();
    for (u32 i = 0; i < N; i++) free(s[i].payload);
    /* the furthest place an entry can have */
    const OskAudioEntry e = { 1, 0xffffffffu, 1 };
    CHECK(osk_audio_entry_offset(&e) == 0xffffffffull * OSK_PAK_DATA_ALIGN);
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    char pak[512];
    snprintf(pak, sizeof pak, "%s/osk_audio_test.osk", tmp ? tmp : ".");
    test_pan_and_attenuation();
    test_big_table_of_contents(pak);
    test_mix_kernels();
    test_stream_ring();
    write_fixture(pak);
    test_mixer_sum_and_clamp(pak);
    test_duration_and_voice_state(pak);
    test_stream_matches_resident(pak);
    test_voices_music_descriptors(pak);
    test_threaded(pak);
    test_parity_spatial_reverb_doppler();
    test_interior_reverb_level(pak);
    test_soundscape_landing_fades_and_ducking(pak);
    test_cuts_do_not_click(pak);
    test_occlusion_does_not_click(pak);
    test_panned_stereo_keeps_both_channels();
    test_full_queue_loses_nothing(pak);
    test_reverb_room_changes(pak);
    test_reverb_all_presets_soak(pak);
    test_finite_loop_reaches_outro();
    test_streams_busy_fallback(pak);
    test_nan_position_recovers(pak);
    test_water_bed_stays_at_the_water(pak);
    remove(pak);
    printf("audio runtime: ok\n");
    return 0;
}
