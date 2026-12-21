/* Dialogue runtime (engine/dialogue). Owner: Q2.
 *
 * Talking to an NPC with Skyrim's DIAL/INFO data (osk/records_dialogue.h, tables owned by the quest system):
 *   begin(actor)  -> greeting: the best 'HELO' topic info whose quest is running and whose conditions pass for the
 *                    speaker (fallback 'IDLE'); story event ADIA ("actor dialogue") is sent.
 *   topic list    -> the starting topics of top-level branches (DLBR flag 0x1) of running quests with at least one
 *                    info that passes for the speaker; after a line, its TCLT choices (or the top-level list again).
 *   say(info)     -> responses one at a time: text from 'STRD', voice "sound/voice/<plugin>/<voice type>/<stem>_<n>.fuz"
 *                    -> osk_path_key -> osk_audio_play at the speaker's position (voices.osk); begin fragment
 *                    (akSpeakerRef) before the first response, end fragment after the last; say-once / talked-to-PC.
 *                    Line timing (H3): the voice clip's real length (osk_audio_clip_duration) + voice_pad_seconds; the
 *                    clock starts when the mixer starts the voice (osk_audio_voice_state, at most 1 s wait for data) and
 *                    the line never ends while its voice is still audible. Text estimate when there is no clip.
 *   goodbye flag or Cancel ends the conversation.
 * Also the quest system's scene_line hook (scene dialogue actions show a subtitle and play their voice).
 * Game thread only. One conversation at a time. */
#ifndef OSK_DIALOGUE_H
#define OSK_DIALOGUE_H

#include <osk/types.h>

#include "quest/quest.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_DIALOGUE_MAX_CHOICES 64 /* the line's own choices and the top-level topics (the menu scrolls) */

typedef struct OskDialogueConfig {
    int use_audio;        /* 1: play voice lines with engine/audio (osk_audio_play) */
    f32 chars_per_second; /* subtitle time when no voice plays (default 14) */
    f32 min_line_seconds; /* default 1.5 */
    f32 voice_pad_seconds; /* pause after a voiced response (default 0.3) */
    /* where a reference is (actors move; quest ref state is the fallback). Optional. */
    int (*actor_position)(void *user, u32 ref, f32 pos[3]);
    /* H3: NPC_ whose traits (voice type) the actor uses, e.g. osk_actors_traits_npc (levelled actors and LVLN traits
     * templates are resolved there). Optional; 0 or unset = the quest system's REFL base / NPC_ template walk. */
    u32 (*actor_traits_npc)(void *user, u32 ref);
    void *user;
    /* Q3: scene lines (scene_line hook) show their subtitle and play their voice only when the speaker is loaded
     * (actor_position answers, when set) and within this distance of the listener (osk_dialogue_set_listener) in the
     * same worldspace / interior. Other scene lines still run (fragments, timing) silently. Default 1500 units: an
     * engine choice (Skyrim.esm has no subtitle distance GMST; fAIInDialogueModeWithPlayerDistance is 500). */
    f32 scene_hearing_radius;
    /* The player took a line with a speech check (OSK_QSPEECH_*, osk_dialogue_check): kind, whether it works, with whom,
     * the INFO answering. The speech skill gain is the line's script (FavorDialogueScript); do not give it again.
     * What it leads to (bribed, gift, favour, investment, brawl) is OskQuestCallbacks.service. Optional. */
    void (*speech_check)(void *user, int kind, int passed, u32 speaker, u32 info);
    /* The player's bounty with the hold whose law `speaker` keeps (its crime faction): the text tag <CrimeGold> of the
     * guards' lines ("I'll pay off my bounty. (<CrimeGold> gold)"). Optional; unset, the tag stays as it is. */
    s32 (*crime_gold)(void *user, u32 speaker);
} OskDialogueConfig;

/* A line that tries to talk somebody round. Skyrim rolls no dice: persuading works at a Speech skill (the globals
 * SpeechVeryEasy .. SpeechVeryHard) or with the Amulet of Articulation worn, intimidating and bribing by formula
 * (osk_quest_intimidate_succeeds, osk_quest_bribe_cost), a brawl always. */
typedef struct OskDialogueCheck {
    u8 kind;                     /* OSK_QSPEECH_*, 0 = an ordinary line */
    u8 passes;                   /* it works now */
    u8 tested;                   /* the topic's conditions test for it (0: the answer is the same either way) */
    u8 pad;
    s32 need;                    /* Speech skill asked for (persuade), gold (bribe) */
} OskDialogueCheck;

typedef struct OskDialogueInput {
    int up, down, confirm, cancel, skip; /* edge-triggered */
} OskDialogueInput;

typedef struct OskDialogueView {
    int active;
    u32 speaker;                 /* actor ref */
    const char *speaker_name;
    const char *line;            /* current response text ("" while choosing) */
    int speaking;                /* 1 while a line plays (choices hidden) */
    u32 info, topic;             /* INFO being said, its topic */
    u64 voice_key;               /* voice file key of the current response (0 = none) */
    int voice_playing;           /* osk_audio_play accepted the key */
    int voice_state;             /* OSK_VOICE_* of the current response's voice */
    f32 line_seconds;            /* planned length of the current response */
    int line_timed_by_clip;      /* 1: line_seconds comes from the voice clip, 0: text estimate */
    u32 nchoices;
    u32 nlinked;                          /* the first of them answer the line just said; the rest are general topics */
    const char *choices[OSK_DIALOGUE_MAX_CHOICES];
    u32 choice_topic[OSK_DIALOGUE_MAX_CHOICES];
    u8 choice_new[OSK_DIALOGUE_MAX_CHOICES]; /* not heard yet */
    u8 choice_script[OSK_DIALOGUE_MAX_CHOICES]; /* the line it leads to runs a script ("I'm ready." sets MQ301 120; "Not quite yet." does not) */
    u32 turn;                    /* counts up with every line and every list of choices */
    int selected;
    /* subtitle of a scene line (shown while no conversation is active) */
    const char *subtitle_speaker, *subtitle;
    /* OSK_INFO_F_* of the line being said: CAN_MOVE (the player may walk while it plays), WALK_AWAY_INVIS, FORCE_SUBTITLE,
     * NO_LIP, SPENDS_FAVOR (a follower's favour is used up: the caller ends the favour state) */
    u32 line_flags;
    /* TRDT of the current response: 0 neutral, 1 anger, 2 disgust, 3 fear, 4 sad, 5 happy, 6 surprise, 7 puzzled, and how
     * much (0..100); -1 while nothing is said. Scene lines and barks too: osk_dialogue_emotion. */
    int emotion, emotion_value;
    OskDialogueCheck check;      /* of the line the player took last (what the speaker answers now) */
    OskDialogueCheck choice_check[OSK_DIALOGUE_MAX_CHOICES];
} OskDialogueView;

typedef struct OskDialogueStats {
    u32 conversations, lines, voiced_lines, voice_missing, fragments, topics_listed, greetings_missing;
    u32 list_us_max, pick_us_max;
    u32 timed_by_clip, timed_by_text; /* responses whose length came from the clip / the text estimate */
    u32 voices_started;               /* voices that reached OSK_VOICE_PLAYING */
    u32 barks, barks_none;            /* osk_dialogue_bark: lines heard, asked for with none to say */
    u32 checks, checks_passed;        /* speech checks the player took */
    u32 scene_heard, scene_unheard;   /* Q3: scene lines shown/voiced vs. run silently (speaker not loaded / far) */
} OskDialogueStats;

void osk_dialogue_default_config(OskDialogueConfig *cfg);
/* Binds to a quest system (its tables, VM and bindings). Installs the scene_line hook (keeps other hooks). */
OskResult osk_dialogue_init(OskQuestSys *qs, const OskDialogueConfig *cfg);
void osk_dialogue_shutdown(void);

/* Starts a conversation with `actor` (ACHR form). Returns 1 if the actor has something to say or a topic. */
int osk_dialogue_begin(u32 actor);
/* Starts a conversation with `actor` opening on `topic` (Force Greet); falls back to osk_dialogue_begin when no INFO
 * of the topic passes for the actor. */
int osk_dialogue_begin_topic(u32 actor, u32 topic);
/* The speaker walks up and speaks first, as an arresting guard does: only the starting topic of a blocking branch (DLBR
 * flag 0x2) that is a force greet ('PFGT': DialogueCrimeGuards' DGCrimeForcegreet "Wait... I know you.", its conditions
 * GetAlarmed / GetCrimeGold ..) with a line that passes for the actor opens it, by quest and topic priority. Returns 0 and changes nothing when there is none (no such data: the caller
 * has its own way). */
int osk_dialogue_force_greet(u32 actor);
/* Q3: where the player hears from (feet position; world = exterior worldspace or 0, cell = interior or 0). Until it
 * is called every scene line counts as heard (tools without a world). */
void osk_dialogue_set_listener(const f32 pos[3], u32 world, u32 cell);
void osk_dialogue_end(void);
void osk_dialogue_leave(void); /* T-QUEST8: the player's way out (Cancel): a walk-away line first, if there is one */
int osk_dialogue_active(void);
/* Issue 4 lip sync: the voices playing now (conversation line, scene lines, barks) and who says them; returns the
 * count (<= cap). Finished handles may be listed until the line ends (osk_audio_voice_level answers 0 for them). */
u32 osk_dialogue_voices(u32 *speakers, u32 *voices, u32 cap); /* voices: OskVoice handles */
/* Per frame: advances lines (voice end or subtitle time), handles input. */
void osk_dialogue_update(f32 dt, const OskDialogueInput *in);
const OskDialogueView *osk_dialogue_view(void);
/* Chooses topic i of the current list (same as moving the selection and confirming). */
int osk_dialogue_choose(u32 index);
void osk_dialogue_skip(void); /* to the next line */
void osk_dialogue_stats(OskDialogueStats *out);
/* T-CHARS3: scene lines started since the last call (heard or not): speaker ref + line seconds. Feeds head tracking. */
u32 osk_dialogue_drain_scene_lines(u32 *speakers, f32 *seconds, u32 cap);

/* What people say of their own accord: a greeting as the player comes by ('HELO'), chatter ('IDLE'), and in fights
 * ('NOTC' it begins, 'TAUT', 'ATCK', 'HIT_', 'DETH', 'COTN' it is over ...). Asks for a line of that topic subtype; the
 * best one is looked for over the next frames (a slice of OSK_DIALOGUE_BARK_US each) and then heard. `now`: it takes the
 * place of what the speaker is saying. Returns 0 when it cannot be (not loaded or out of hearing, busy speaking, in
 * conversation, too many asked for). */
#define OSK_DIALOGUE_BARK_US 200u
int osk_dialogue_bark(u32 speaker, u32 subtype, int now);
int osk_dialogue_speaking(u32 ref); /* a line of theirs is being heard */
/* The face `ref` makes: 1 and TRDT type (0..7) / value (0..100) of what they say now (conversation, scene, bark), 0 when
 * they say nothing. The same as the conditions GetDialogueEmotion / GetDialogueEmotionValue answer. */
int osk_dialogue_emotion(u32 ref, int *type, int *value);
/* Issue #4: a shout's words, the VoicePowers lines for the speaker's voice type and the shout (GetEquippedShout):
 * shout_begin as it draws breath ('VPSS', else 'VPSL': Alduin's "Yol"), shout_release as it lets the shout out ('VPES' /
 * 'VPEL': "Toor Shul"; by itself OSK_SHOUT_RELEASE_S after the beginning when nothing calls it). Heard at once and over
 * any scene, out to 9000 units. shout 0: the first shout in the speaker's spell list with words. Returns 1 when a line
 * started. */
enum { OSK_SHOUT_BEGIN = 0, OSK_SHOUT_BEGIN_LONG, OSK_SHOUT_RELEASE, OSK_SHOUT_RELEASE_LONG };
#define OSK_SHOUT_RELEASE_S 1.6f
int osk_dialogue_shout_begin(u32 speaker, u32 shout);
int osk_dialogue_shout_release(u32 speaker);
/* One VoicePowers topic (OSK_SHOUT_*, else its short / long twin) of `shout` for `speaker`, now and without a timer:
 * the player's own shout (issue #4): OSK_SHOUT_BEGIN_LONG "Fus..." as a held shout passes its second word, then on
 * release OSK_SHOUT_BEGIN "Fus!" (one word), OSK_SHOUT_RELEASE "Ro!" (two) or OSK_SHOUT_RELEASE_LONG "Ro...Da!" (three).
 * Returns 1 when a line started. */
int osk_dialogue_shout_say(u32 speaker, u32 shout, int topic);

/* Save / load of what the conversation layer remembers (lines heard, lines said lately, rumour turn). Signatures fit
 * osk_quest_set_save_extra(qs, osk_dialogue_save, osk_dialogue_load, NULL): save(NULL, NULL, 0) returns the size
 * needed. load with data NULL (or a v1 quest save without the chunk) forgets everything: new game / old save. */
u32 osk_dialogue_save(void *user, void *out, u32 cap);
void osk_dialogue_load(void *user, const void *data, u32 size);
void osk_dialogue_reset_memory(void);

/* Helpers (also used by tools/tests). */
u32 osk_dialogue_pick_info(u32 topic, u32 speaker);          /* first passing INFO of topic for speaker */
u64 osk_dialogue_voice_key(u32 info, u32 response_number, u32 speaker, char *path_out, u32 cap);
u32 osk_dialogue_voice_type(u32 speaker);                      /* VTYP used for the speaker's voice files */
u32 osk_dialogue_list_topics(u32 speaker, u32 *topics, u32 cap); /* available top-level topics */
u32 osk_dialogue_topic_quest(u32 topic);                        /* the quest a topic belongs to, or 0 */
u32 osk_dialogue_quest_asked(u32 speaker, u32 quest);           /* .. heard before or not */
u32 osk_dialogue_quest_topic(u32 speaker, u32 quest);           /* a top-level topic of quest with an unheard line, or 0 */
/* Is `topic` (answered with `info`) a speech check for `speaker`? Returns its OSK_QSPEECH_* kind. */
int osk_dialogue_check(u32 topic, u32 info, u32 speaker, OskDialogueCheck *out);

#ifdef __cplusplus
}
#endif

#endif
