/* Music rules (engine/audio/music.h) heard in the mixed output: every track is a tone of its own, and the level of each
 * tone says what plays and how loud. No game data, no device. */
#include "audio/audio.h"
#include "audio/music.h"
#include "audio_fixture.h"
#include "core_check.h"

enum { EXPLORE, COMBAT, COMBAT_DRAGON, STINGER, LAYER1, LAYER2, LAYER3, FINALE, TONES }; /* tracks 0..6 are these too */
enum { T_EXPLORE, T_COMBAT, T_STINGER, T_DUNGEON };
#define RATE 8000u
static const u32 k_hz[TONES] = {300, 500, 900, 1100, 1300, 1500, 1700, 700};
static const u32 k_len[TONES] = {60, 60, 60, 10, 3, 3, 3, 5};
static const char *const k_name[TONES] = {"m/explore.xwm", "m/combat.xwm", "m/dragon.xwm", "m/stinger.xwm",
                                          "m/l1.xwm", "m/l2.xwm", "m/l3.xwm", "m/finale.xwm"};
static u32 s_hz;
static s16 gen(u32 i, u32 c) { (void)c; return (s16)(3000.0 * sin(6.283185307 * s_hz * (i % RATE) / RATE)); }

static OskSscTrack s_trk[8];
static OskSscMusicType s_type[4];
static u32 s_refs[16];
static f32 s_level[TONES], s_full = 1.0f; /* 1 = as loud as a track at full volume */
static int s_dragon;

/* Runs `seconds` and measures the last tenth of a second. */
static void run(f32 seconds)
{
    static s16 pcm[2 * 800];
    const u32 frames = (u32)(seconds * 60.0f + 0.5f);
    const u32 window = 6;
    static f32 w[6 * 800];
    for (u32 f = 0; f < frames; f++) {
        osk_audio_update(NULL);
        osk_music_update(1.0f / 60.0f, 1, s_dragon);
        while (osk_audio_pump_io()) {
        }
        osk_audio_render(pcm, 800);
        if (f + window >= frames)
            for (u32 i = 0; i < 800; i++) w[(f + window - frames) * 800 + i] = pcm[2 * i];
    }
    for (u32 t = 0; t < TONES; t++) {
        double re = 0, im = 0;
        for (u32 i = 0; i < 4800; i++) {
            re += w[i] * cos(6.283185307 * k_hz[t] * i / 48000.0);
            im += w[i] * sin(6.283185307 * k_hz[t] * i / 48000.0);
        }
        s_level[t] = (f32)(sqrt(re * re + im * im) / 2400.0) / s_full;
    }
}
#define PLAYS(t, want, tol) CHECK(fabsf(s_level[t] - (want)) < (tol))
#define QUIET(t) CHECK(s_level[t] < 0.05f)

static void setup(void)
{
    for (u32 i = 0; i < 7; i++) {
        s_trk[i] = (OskSscTrack){.key = osk_path_key(k_name[i]), .hour_mask = OSK_SSC_ALL_HOURS, .form_id = 0x100 + i};
        s_refs[i] = i;
    }
    s_trk[COMBAT].flags = OSK_SSC_TRK_NO_DRAGON;
    s_trk[COMBAT_DRAGON].flags = OSK_SSC_TRK_DRAGON;
    s_refs[7] = 7;
    s_refs[8] = LAYER1, s_refs[9] = OSK_SSC_NONE, s_refs[10] = LAYER2, s_refs[11] = OSK_SSC_NONE, s_refs[12] = LAYER3;
    s_trk[7] = (OskSscTrack){.hour_mask = OSK_SSC_ALL_HOURS, .form_id = 0x107, .type = OSK_SSC_TRK_PALETTE, .duration = 10.0f,
                             .fade_out = 2.0f, .first_child = 8, .child_count = 5};
    s_type[T_EXPLORE] = (OskSscMusicType){.priority = 50, .fade = 2.0f, .first_track = EXPLORE, .track_count = 1};
    s_type[T_COMBAT] = (OskSscMusicType){.priority = 30, .flags = OSK_SSC_MUSF_DUCKS | OSK_SSC_MUSF_CYCLE, .ducking_cdb = 10000,
                                         .fade = 1.0f, .first_track = COMBAT, .track_count = 2};
    s_type[T_STINGER] = (OskSscMusicType){.priority = 10, .flags = OSK_SSC_MUSF_DUCKS | OSK_SSC_MUSF_PLAYS_ONE,
                                          .ducking_cdb = 1200, .first_track = STINGER, .track_count = 1};
    s_type[T_DUNGEON] = (OskSscMusicType){.priority = 50, .fade = 1.0f, .first_track = 7, .track_count = 1};
}

static void fresh(void)
{
    static OskSscMusicCues cues;
    static const f32 times[2] = {4.0f, 8.0f};
    cues = (OskSscMusicCues){.finale_key = osk_path_key(k_name[FINALE]), .track_index = COMBAT, .cue_count = 2};
    const OskMusicTable t = {.types = s_type, .tracks = s_trk, .refs = s_refs, .cues = &cues, .cue_times = times,
                             .type_count = 4, .track_count = 8, .ref_count = 13, .cue_count = 1, .cue_time_count = 2};
    osk_music_shutdown();
    s_dragon = 0;
    run(0.5f);
    osk_music_init(&t, 1);
}

int main(int argc, char **argv)
{
    char p[512];
    FixSound s[TONES];
    snprintf(p, sizeof p, "%s/music_test.osk", argc > 1 ? argv[1] : ".");
    for (u32 i = 0; i < TONES; i++) {
        s_hz = k_hz[i];
        s[i] = fix_sound(osk_path_key(k_name[i]), RATE, 1, RATE * k_len[i], 0, 0, gen);
    }
    CHECK(fix_write_pak(p, s, TONES));
    for (u32 i = 0; i < TONES; i++) free(s[i].payload);
    OskAudioConfig c = {0};
    CHECK(osk_audio_init(&c) == OSK_OK);
    CHECK(osk_audio_mount(p) == OSK_OK);
    setup();

    /* a place's music, then a stinger over it: it starts at once, the other goes down 12 dB in 6 s and back up in 8 */
    fresh();
    osk_music_add(T_EXPLORE);
    run(1.0f);
    s_full = s_level[EXPLORE];
    CHECK(s_full > 100.0f);
    osk_music_add(T_STINGER);
    run(0.3f);
    CHECK(s_level[STINGER] > 0.9f);
    CHECK(s_level[EXPLORE] > 0.9f);
    run(6.7f);
    PLAYS(EXPLORE, 0.25f, 0.03f);
    CHECK(osk_music_wants(T_STINGER));
    run(4.0f); /* over after its one track */
    CHECK(!osk_music_wants(T_STINGER));
    QUIET(STINGER);
    CHECK(s_level[EXPLORE] > 0.3f && s_level[EXPLORE] < 0.7f);
    run(8.0f);
    PLAYS(EXPLORE, 1.0f, 0.05f);

    /* a fight: at once, the place's music silent under it; at its end the next cue point, then the finale */
    osk_music_add(T_COMBAT);
    run(0.3f);
    CHECK(s_level[COMBAT] > 0.9f);
    QUIET(COMBAT_DRAGON);
    run(5.7f); /* 6 s, past the first cue */
    QUIET(EXPLORE);
    osk_music_remove(T_COMBAT);
    run(1.5f); /* 7.5: not yet at the second */
    CHECK(s_level[COMBAT] > 0.9f);
    QUIET(FINALE);
    run(3.0f); /* 10.5: 2.5 s past it */
    CHECK(s_level[FINALE] > 0.6f);
    CHECK(s_level[COMBAT] > 0.4f && s_level[COMBAT] < 0.8f);
    run(4.5f); /* 15: all over, and the place's music coming back */
    QUIET(COMBAT);
    QUIET(FINALE);
    CHECK(s_level[EXPLORE] < 0.4f);
    run(8.0f);
    PLAYS(EXPLORE, 1.0f, 0.05f);

    /* against a dragon: the other track */
    fresh();
    s_dragon = 1;
    osk_music_add(T_COMBAT);
    run(1.0f);
    CHECK(s_level[COMBAT_DRAGON] > 0.9f);
    QUIET(COMBAT);

    /* from place to place: the old one fades over its own time while the new one starts; a palette plays its layers together */
    fresh();
    osk_music_add(T_EXPLORE);
    run(1.0f);
    osk_music_remove(T_EXPLORE);
    osk_music_add(T_DUNGEON);
    run(1.0f);
    CHECK(s_level[EXPLORE] > 0.6f && s_level[EXPLORE] < 0.8f); /* half way, equal power */
    CHECK(s_level[LAYER1] > 0.8f);
    run(1.5f);
    QUIET(EXPLORE);
    CHECK(s_level[LAYER1] > 0.8f && s_level[LAYER2] > 0.8f && s_level[LAYER3] > 0.8f);
    run(3.0f); /* each layer goes on by itself */
    CHECK(s_level[LAYER1] > 0.8f && s_level[LAYER2] > 0.8f && s_level[LAYER3] > 0.8f);
    run(4.0f); /* the palette's end: silence */
    QUIET(LAYER1);
    QUIET(LAYER2);
    run(2.0f); /* and round again */
    CHECK(s_level[LAYER1] > 0.8f && s_level[LAYER3] > 0.8f);

    /* leaving and coming straight back: it is not cut off for good */
    fresh();
    osk_music_add(T_EXPLORE);
    run(1.0f);
    osk_music_remove(T_EXPLORE);
    run(0.5f);
    osk_music_add(T_EXPLORE);
    run(4.0f);
    PLAYS(EXPLORE, 1.0f, 0.05f);

    OskAudioStats st;
    osk_audio_get_stats(&st);
    CHECK(st.load_errors == 0);
    osk_music_shutdown();
    osk_audio_shutdown();
    remove(p);
    printf("music: ok\n");
    return 0;
}
