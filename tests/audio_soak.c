/* Issue #19: can the sound get into a state it does not come out of? Drives the real mixer, IO and soundscape
 * synchronously and looks at every value that feeds back or carries over after every buffer.
 *
 *   test_audio_soak                               synthetic sounds: hostile input, every room, a damaged state heals
 *   test_audio_soak --data DIR/ [--cell HEX] [--minutes N] [--seed N]
 *                                                 the game's own sounds: a long fight in a cell (default: Helgen Keep,
 *                                                 0005DE24), all voices busy, menus, dialogue, music, cell changes
 * Nothing is played: buffers are only measured. */
#include "audio/audio.h"
#include "audio/audio_internal.h"
#include "audio/soundscape.h"
#include "audio_fixture.h"
#include "core_check.h"

#include <math.h>

#define GRAIN 512
static s16 g_out[2 * GRAIN];
static u64 g_seed = 0x2545F4914F6CDD1Dull;
static u32 rnd32(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return (u32)(g_seed >> 32);
}
static f32 rndf(f32 lo, f32 hi) { return lo + (hi - lo) * (f32)(rnd32() >> 8) * (1.0f / 16777216.0f); }

static struct { /* of the whole run */
    u32 grains, rail_run, rail_run_max, flat_run, flat_run_max;
    u64 rail_samples;
    s16 last;
} R;

static int in_range(s32 v, s32 lo, s32 hi) { return v >= lo && v <= hi; }

/* What the mixer keeps from one buffer to the next must be what sound can leave there. */
static void check_state(void)
{
    const OskAudio *a = osk_audio_state;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++) {
        const OskMixVoice *v = &a->mix[i];
        if (v->state != VOICE_PLAY)
            continue;
        CHECK(v->fade >= 0.0f && v->fade <= 1.0f && v->fade_rate >= 0.0f && v->fade_rate < 1.0f);
        CHECK(v->volume >= 0.0f && v->volume <= 1.0f && v->pan >= -1.0f && v->pan <= 1.0f);
        CHECK(in_range(v->gl, 0, 32767) && in_range(v->gr, 0, 32767) && in_range(v->fold, 0, 32767));
        CHECK(in_range(v->lpf_state[0], -32768, 32767) && in_range(v->lpf_state[1], -32768, 32767));
        CHECK(v->lpf > 0.0f && v->lpf <= 1.0f && v->ncarry <= 2u && v->step > 0 && v->step <= 4ull << 32);
        CHECK(v->frame <= v->total_frames && v->end <= v->total_frames && v->loop_start < v->end);
    }
    CHECK(in_range(a->rev_lpf[0], -32768, 32767) && in_range(a->rev_lpf[1], -32768, 32767));
    CHECK(in_range(a->rev_wet_acc, 0, 32767 * 256) && in_range(a->rev_early_acc, 0, 32767 * 256));
    CHECK(a->reverb_mix.decay >= 0.0f && a->reverb_mix.decay <= 0.92f);
}

static void grain(void)
{
    while (osk_audio_pump_io()) {
    }
    osk_audio_render(g_out, GRAIN);
    check_state();
    R.grains++;
    int all_rail = 1, all_same = 1;
    for (u32 i = 0; i < 2 * GRAIN; i += 2) {
        const int rail = g_out[i] == 32767 || g_out[i] == -32768;
        R.rail_samples += (u64)rail;
        all_rail &= rail;
        all_same &= g_out[i] == g_out[0];
    }
    R.rail_run = all_rail ? R.rail_run + 1 : 0;
    R.flat_run = all_same && g_out[0] && g_out[0] == R.last ? R.flat_run + 1 : 0;
    R.last = g_out[2 * GRAIN - 2];
    if (R.rail_run > R.rail_run_max) R.rail_run_max = R.rail_run;
    if (R.flat_run > R.flat_run_max) R.flat_run_max = R.flat_run;
}

static s32 peak(int grains)
{
    s32 p = 0;
    while (grains-- > 0) {
        osk_audio_update(NULL);
        grain();
        for (u32 i = 0; i < 2 * GRAIN; i++)
            if (abs(g_out[i]) > p)
                p = abs(g_out[i]);
    }
    return p;
}

static void stop_all(void)
{
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        osk_audio_stop((osk_audio_state->game[i].gen << 8) | i, 0.0f);
}
static u32 healed(void)
{
    OskAudioStats s;
    osk_audio_get_stats(&s);
    return s.healed;
}

/* ---- synthetic */
static s16 gen_noise(u32 i, u32 c)
{
    u32 x = (i + 1u) * 2654435761u + c * 977u;
    x ^= x >> 15;
    x *= 2246822519u;
    return (s16)((s32)((x ^ (x >> 13)) & 0xffffu) - 32768);
}
static s16 gen_low(u32 i, u32 c) { return (s16)(-9000.0 + 6000.0 * sin((double)i * 0.01 + c)); } /* below 0 throughout */
static s16 gen_tone(u32 i, u32 c) { return (s16)(12000.0 * sin((double)i * (c ? 0.031 : 0.05))); }
#define KEY_TONE osk_path_key("sound/tone.wav")
#define KEY_NOISE osk_path_key("sound/noise.wav")
#define KEY_LOW osk_path_key("sound/low.wav")

static void start(const char *pak)
{
    OskAudioConfig c = { 0 };
    c.grain = GRAIN;
    CHECK(osk_audio_init(&c) == OSK_OK);
    CHECK(osk_audio_mount(pak) == OSK_OK);
}

static OskAudioReverb any_room(void)
{
    const OskAudioReverb r = { .wet = rndf(0.f, 1.f), .decay = rndf(0.f, 1.2f), .damping = rndf(-.1f, 1.1f), .delay_ms = rndf(0.f, 100.f),
                               .early_wet = rndf(0.f, 1.f), .early_delay_ms = rndf(0.f, 80.f), .diffusion = rndf(0.f, 1.f),
                               .density = 1.f, .transition_sec = rndf(0.f, 2.f) };
    return r;
}

/* Any room, driven as hard as it goes, is silent again after its tail: exactly 0, not almost. */
static void test_rooms_decay_to_nothing(const char *pak)
{
    start(pak);
    for (int k = 0; k < 60; k++) {
        OskAudioReverb r = any_room();
        if (k < 8) { /* the longest the runtime allows, at the ends of the damping */
            r.wet = r.early_wet = 1.f, r.decay = .92f, r.damping = k & 1 ? 1.f : 0.f, r.diffusion = k & 2 ? 1.f : 0.01f;
            r.delay_ms = k & 4 ? 78.f : 8.f;
        }
        osk_audio_set_reverb(&r);
        for (int i = 0; i < 12; i++) {
            OskPlayParams p;
            osk_audio_default_params(&p);
            p.loop = 1, p.volume = k & 1 ? 1.f : 0.1f;
            osk_audio_play(i & 1 ? KEY_NOISE : KEY_LOW, &p);
        }
        peak(60);
        stop_all();
        peak(1200); /* 12.8 s */
        CHECK(peak(8) == 0);
        for (u32 i = 0; i < OSK_AUDIO_REVERB_SAMPLES; i++)
            CHECK(osk_audio_state->rev_buf[0][i] == 0 && osk_audio_state->rev_buf[1][i] == 0);
    }
    CHECK(healed() == 0);
    osk_audio_shutdown();
}

/* NaN and infinities from the game side, for every value it can hand over: nothing of it stays. */
static void test_hostile_input(const char *pak)
{
    start(pak);
    static const f32 bad[] = { NAN, -NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 0.f, -1.f };
#define BAD bad[rnd32() % 8u]
#define MAYBE(ok) (rnd32() % 3u ? (ok) : BAD)
    OskVoice v[64] = { 0 };
    for (int g = 0; g < 20000; g++) {
        OskAudioListener l = { { MAYBE(0.f), MAYBE(0.f), 0.f }, { 0.f, MAYBE(1.f), 0.f }, { 0.f, 0.f, 1.f } };
        osk_audio_update(&l);
        const u32 k = rnd32() % 64u;
        OskPlayParams p;
        switch (rnd32() % 12u) {
        case 0: case 1: case 2:
            osk_audio_default_params(&p);
            p.volume = MAYBE(.5f), p.pitch = MAYBE(1.f), p.pan = MAYBE(0.f), p.fade_in = MAYBE(.1f);
            p.positional = rnd32() & 1u, p.loop = (s8)(rnd32() % 3u) - 1, p.stream = rnd32() & 1u, p.category = (u8)(rnd32() % 6u);
            p.pos[0] = MAYBE(100.f), p.pos[1] = MAYBE(100.f);
            p.loop_start_sec = MAYBE(0.f), p.loop_end_sec = MAYBE(.2f), p.loop_count = rnd32() % 3u;
            v[k] = osk_audio_play(rnd32() & 1u ? KEY_NOISE : KEY_TONE, &p);
            break;
        case 3: osk_audio_stop(v[k], MAYBE(.05f)); break;
        case 4: osk_audio_set_volume(v[k], MAYBE(.5f)); break;
        case 5: osk_audio_set_pitch(v[k], MAYBE(1.2f)); break;
        case 6: { const f32 q[3] = { MAYBE(50.f), BAD, 0.f }; osk_audio_set_position(v[k], q); osk_audio_set_velocity(v[k], q); break; }
        case 7: {
            const OskAudioReverb r = { .wet = MAYBE(.4f), .decay = MAYBE(.9f), .damping = MAYBE(.3f), .delay_ms = MAYBE(40.f), .early_wet = MAYBE(.3f),
                                       .early_delay_ms = MAYBE(20.f), .diffusion = MAYBE(1.f), .density = MAYBE(1.f), .transition_sec = MAYBE(.5f) };
            osk_audio_set_reverb(&r);
            break;
        }
        case 8: osk_audio_set_category_duck(rnd32() % 5u, MAYBE(.5f)); break;
        case 9: osk_audio_set_underwater(MAYBE(0.f)); break;
        case 10: osk_audio_set_category_volume(rnd32() % 5u, MAYBE(1.f)); break;
        case 11: osk_audio_music_play_looped(rnd32() & 1u ? KEY_NOISE : KEY_TONE, MAYBE(.1f), MAYBE(.1f), MAYBE(0.f), MAYBE(.2f), 1); break;
        }
        grain();
    }
    /* sane input again: the sound is back, and stops when told */
    const OskAudioListener l = { { 0.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f } };
    osk_audio_update(&l);
    osk_audio_set_reverb(NULL);
    osk_audio_set_master_volume(NAN);
    for (u32 c = 0; c < OSK_SCAT_COUNT; c++) osk_audio_set_category_duck(c, 1.f), osk_audio_set_category_volume(c, 1.f);
    osk_audio_set_underwater(0.f);
    osk_audio_music_stop(0.f);
    stop_all();
    peak(1200);
    CHECK(peak(8) == 0);
    for (u32 c = 0; c < OSK_SCAT_COUNT; c++) {
        OskPlayParams p;
        osk_audio_default_params(&p);
        p.category = (u8)c, p.volume = .3f, p.loop = 1;
        const OskVoice q = osk_audio_play(KEY_NOISE, &p);
        CHECK(q && peak(20) > 2000);
        osk_audio_stop(q, 0.f);
        peak(20);
    }
    CHECK(healed() == 0); /* the values were turned away at the door */
    osk_audio_shutdown();
}

/* A state no sound can leave, however it came about: heard normally again within a fifth of a second. */
static void test_damage_heals(const char *pak)
{
    for (int k = 0; k < 24; k++) {
        start(pak);
        OskAudio *a = osk_audio_state;
        const OskAudioReverb room = { .wet = .37f, .decay = .9f, .damping = .3f, .delay_ms = 59.f, .early_wet = .2f, .early_delay_ms = 20.f, .diffusion = 1.f };
        osk_audio_set_reverb(&room);
        OskPlayParams p;
        osk_audio_default_params(&p);
        p.loop = 1, p.volume = .1f;
        const OskVoice v = osk_audio_play(KEY_NOISE, &p);
        peak(200);
        const s32 before = peak(40);
        CHECK(before > 500 && before < 20000);
        OskMixVoice *m = &a->mix[v & 0xff];
        switch (k) {
        case 0: a->rev_lpf[0] = 0x7fffffff; break;
        case 1: a->rev_lpf[1] = (s32)0x80000000; break;
        case 2: a->rev_wet_acc = 0x7fffff00; break;
        case 3: a->rev_early_acc = -5000000; break;
        case 4: a->reverb_mix.decay = NAN; break;
        case 5: a->reverb_mix.decay = 4.f; break;
        case 6: a->reverb_mix.wet = INFINITY; break;
        case 7: a->reverb_mix.damping = -20.f; break;
        case 8: a->rev_dec_q15 = 1 << 20; break;
        case 9: a->rev_xfeed_q15 = -99999; break;
        case 10: a->rev_late_d = 0; break;
        case 11: a->rev_pos = 0x12345678; break;
        case 12: m->fade = NAN; break;
        case 13: m->fade_rate = NAN; m->fade_target = 0.f; break; /* being stopped: it must end */
        case 14: m->gl = 0x7fffffff; break;
        case 15: m->lpf_state[0] = 0x7fffffff; m->lpf = m->lpf_cur = .2f; break;
        case 16: m->lpf = NAN; break;
        case 17: m->step = 0; break;
        case 18: m->step = 77ull << 32; break;
        case 19: m->ncarry = 900; break;
        case 20: m->tl = -400000; break;
        case 21: a->declick[0] = 0x7fffffff; break;
        case 22: m->phase = 1ull << 40; break;
        case 23: m->fold = 1 << 24; break;
        }
        osk_audio_update(NULL);
        while (osk_audio_pump_io()) {
        }
        osk_audio_render(g_out, GRAIN); /* (state not looked at in the buffer that mends it) */
        if (healed() < 1) fprintf(stderr, "damage %d went unnoticed\n", k);
        CHECK(healed() >= 1);
        peak(19); /* 0.2 s */
        const s32 after = peak(150);
        if (k == 13) {
            CHECK(!osk_audio_is_playing(v));
        } else {
            CHECK(osk_audio_is_playing(v));
            CHECK(after > before / 2 && after < before * 2);
            CHECK(a->reverb_mix.wet > .3f && a->rev_wet_acc > 0); /* the room is still this one */
        }
        const u32 once = healed();
        CHECK(once <= 2);
        stop_all();
        peak(1200);
        CHECK(peak(8) == 0 && healed() == once);
        osk_audio_shutdown();
    }
    /* the whole ring on the rail (what issue #19 sounded like): not one impossible value, but no sound either */
    start(pak);
    OskAudio *a = osk_audio_state;
    const OskAudioReverb room = { .wet = 1.f, .decay = .92f, .delay_ms = 60.f, .early_wet = 1.f, .early_delay_ms = 20.f, .diffusion = 1.f };
    osk_audio_set_reverb(&room);
    peak(10);
    for (u32 i = 0; i < OSK_AUDIO_REVERB_SAMPLES; i++) a->rev_buf[0][i] = a->rev_buf[1][i] = -32768;
    peak(600);
    CHECK(peak(8) == 0);
    osk_audio_shutdown();
}

static int synthetic(void)
{
    const char *pak = "test_audio_soak.osk";
    FixSound f[3] = { fix_sound(KEY_NOISE, 32000, 1, 24000, 500, 23000, gen_noise), fix_sound(KEY_LOW, 22050, 2, 30000, 0, 30000, gen_low),
                      fix_sound(KEY_TONE, 22050, 2, 30000, 0, 30000, gen_tone) };
    CHECK(fix_write_pak(pak, f, 3));
    test_rooms_decay_to_nothing(pak);
    test_hostile_input(pak);
    test_damage_heals(pak);
    remove(pak);
    printf("audio soak: %u buffers (%.0f minutes of sound), every value in range after each\n", R.grains, (double)R.grains * GRAIN / 48000.0 / 60.0);
    return 0;
}

/* ---- the game's own sounds */
static u32 g_voices_pak = 0;
static u64 any_line(void) /* a voice clip */
{
    const OskAudioPak *p = &osk_audio_state->paks[g_voices_pak];
    for (int t = 0; t < 50; t++) {
        const OskAudioEntry *e = &p->toc[rnd32() % p->count];
        u32 magic = 0; /* the pack holds the lines' lip movement too */
        if (osk_file_read_at(&((OskAudioPak *)p)->file, osk_audio_entry_offset(e), &magic, sizeof magic) == (s64)sizeof magic && magic == OSK_SOUND_MAGIC) return e->key;
    }
    return 0;
}

static int game(const char *root, u32 cell, f32 minutes)
{
    OskAudioConfig c = { 0 };
    CHECK(osk_audio_init(&c) == OSK_OK);
    static const char *packs[] = { "sounds.osk", "music.osk", "voices.osk", "voices_generic.osk", "voices_quests.osk" };
    for (u32 i = 0; i < OSK_ARRAY_COUNT(packs); i++) {
        char path[600];
        snprintf(path, sizeof path, "%s%s", root, packs[i]);
        if (osk_audio_mount(path) != OSK_OK && i < 4) { /* data of before the whole game's voices has no voices_quests.osk */
            fprintf(stderr, "%s missing\n", path); return 2; }
        if (i == 2) g_voices_pak = osk_audio_state->pak_count - 1u;
    }
    osk_soundscape_preload(root);
    const OskSoundBankHeader *bank = (const OskSoundBankHeader *)osk_audio_state->bank;
    CHECK(bank);
    const OskSoundDesc *d = (const OskSoundDesc *)(osk_audio_state->bank + bank->desc_offset);
    f32 t = 0.f, turn = 0.f;
    const f32 dt = (f32)GRAIN / 48000.f;
    OskAudioListener l = { { 0.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f } };
    f32 centre[3] = { 0.f, 0.f, 0.f };
    u32 table = 0, world = 0; /* world of the cell; 0: indoors */
    { /* the middle of the cell's own emitters */
        u32 n = 0, sz = 0;
        void *blob = osk_audio_load_blob(OSK_SSC_KEY, &sz);
        table = sz;
        const OskSscCell *cs = (const OskSscCell *)osk_ssc_section(blob, OSK_SSC_SEC_CELLS, &n);
        const OskSscEmitter *em = (const OskSscEmitter *)osk_ssc_section(blob, OSK_SSC_SEC_EMITTERS, NULL);
        for (u32 i = 0; i < n; i++)
            if (cs[i].form_id == cell && cs[i].emitter_count) {
                world = cs[i].world;
                for (u32 k = 0; k < cs[i].emitter_count; k++)
                    for (int x = 0; x < 3; x++) centre[x] += em[cs[i].first_emitter + k].pos[x] / (f32)cs[i].emitter_count;
                printf("cell %08X: %u emitters, music type %u\n", cell, cs[i].emitter_count, cs[i].music_type);
            }
        osk_audio_free_blob(blob);
    }
    OskVoice talk[3] = { 0 };
    u32 asked = 0, lines = 0, effects = 0, checks = 0, busiest = 0;
    f32 next_check = 300.f;
    double sum2 = 0.0, cached = 0.0; /* bytes of sounds kept in memory, mean */
    u64 sumn = 0;
    while (t < minutes * 60.f) {
        const f32 phase = fmodf(t, 240.f); /* four minutes: explore, fight, talk, menu, outside for a moment */
        const int fight = phase > 60.f && phase < 150.f, menu = phase > 190.f && phase < 200.f, away = phase > 225.f;
        turn += dt * .4f;
        l.pos[0] = centre[0] + 900.f * sinf(t * .05f), l.pos[1] = centre[1] + 900.f * cosf(t * .037f), l.pos[2] = centre[2];
        l.forward[0] = sinf(turn), l.forward[1] = cosf(turn);
        osk_audio_update(&l);
        OskSoundscapeInput in = { .data_root = root, .dt = dt, .listener = &l, .world_form_id = away ? 0x3Cu : world, .interior_cell = away || world ? 0u : cell,
                                  .hour = 12.f, .player_active = 1, .grounded = 1, .in_combat = (u8)fight, .in_menu = (u8)menu,
                                  .in_dialogue = phase > 155.f && phase < 185.f, .underwater = phase > 205.f && phase < 212.f };
        memcpy(in.player_pos, l.pos, sizeof in.player_pos);
        in.player_vel[0] = 300.f;
        osk_soundscape_update(&in);
        for (u32 k = 0; k < 3; k++) /* people talk all the time, one of them near */
            if (!osk_audio_is_playing(talk[k]) && rnd32() % 200u == 0) {
                OskPlayParams p;
                osk_audio_default_params(&p);
                p.category = OSK_SCAT_VOICE, p.positional = 1, p.loop = 0, p.priority = 200;
                for (int x = 0; x < 3; x++) p.pos[x] = l.pos[x] + rndf(-400.f, 400.f);
                talk[k] = osk_audio_play(any_line(), &p);
                lines += talk[k] != 0;
            }
        if (rnd32() % (fight ? 4u : 40u) == 0) { /* blows, spells, creatures, doors: any effect the game has */
            const OskSoundDesc *s = &d[rnd32() % bank->desc_count];
            if (!(s->flags & OSK_SDESC_LOOP)) {
                asked++;
                const f32 at[3] = { l.pos[0] + rndf(-900.f, 900.f), l.pos[1] + rndf(-900.f, 900.f), l.pos[2] };
                effects += osk_audio_play_desc(s, rnd32() % 8u ? at : NULL, 1.f) != 0;
            }
        }
        grain();
        OskAudioStats as;
        osk_audio_get_stats(&as);
        if (as.active_voices > busiest) busiest = as.active_voices;
        CHECK(as.healed == 0);
        cached += (double)as.cache_bytes;
        for (u32 i = 0; i < 2 * GRAIN; i++) sum2 += (double)g_out[i] * g_out[i];
        sumn += 2 * GRAIN;
        t += dt;
        if (t >= next_check && !fight && !away && phase > 20.f) { /* everything off: the room rings out to 0, and sound comes back */
            next_check += 300.f;
            stop_all();
            peak(1200);
            CHECK(peak(8) == 0);
            u32 busy = 0;
            for (u32 i = 0; i < OSK_AUDIO_VOICES; i++) busy += osk_audio_state->mix[i].state != VOICE_IDLE;
            osk_audio_get_stats(&as);
            CHECK(busy == 0 && as.active_streams == 0);
            for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++) CHECK(atomic_load(&osk_audio_state->cache[i].refs) == 0);
            checks++;
        }
    }
    OskAudioStats as;
    osk_audio_get_stats(&as);
    printf("%.0f minutes in %08X: %u lines, %u of %u effects started, busiest %u voices, RMS %.0f, %llu samples clipped (%.4f %%), longest clipped run %u buffers, "
           "longest stuck run %u, underruns %u, refused %u, table %u KB, sounds in memory %.0f KB (mean), load errors %u, healed %u, rang out to 0 %u times\n",
           (double)minutes, cell, lines, effects, asked, busiest, sqrt(sum2 / (double)(sumn ? sumn : 1)), (unsigned long long)R.rail_samples,
           100.0 * (double)R.rail_samples / ((double)R.grains * GRAIN), R.rail_run_max, R.flat_run_max, as.underruns, as.rejected_plays, table / 1024u, cached / (double)(R.grains ? R.grains : 1) / 1024.0,
           as.load_errors, as.healed, checks);
    CHECK(R.rail_run_max <= 1 && R.flat_run_max == 0 && as.load_errors == 0);
    osk_audio_shutdown();
    return 0;
}

int main(int argc, char **argv)
{
    const char *data = NULL;
    u32 cell = 0x0005DE24u;
    f32 minutes = 60.f;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--data")) data = argv[i + 1];
        else if (!strcmp(argv[i], "--cell")) cell = (u32)strtoul(argv[i + 1], NULL, 16);
        else if (!strcmp(argv[i], "--minutes")) minutes = (f32)atof(argv[i + 1]);
        else if (!strcmp(argv[i], "--seed")) g_seed ^= strtoull(argv[i + 1], NULL, 10) * 0x9E3779B97F4A7C15ull;
    }
    return data ? game(data, cell, minutes) : synthetic();
}
