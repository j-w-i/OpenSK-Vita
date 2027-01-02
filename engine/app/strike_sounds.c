/* strike_sounds.h */
#include "app/strike_sounds.h"

#include "asset/pak.h"
#include "asset/resource.h"
#include "audio/audio.h"
#include "audio/soundscape.h"
#include "core/log.h"
#include "core/mem.h"

#include <osk/hash.h>

#include <stdlib.h>
#include <string.h>

static struct {
    void *blob;
    const OskCsndHeader *h;
    const u16 *matrix;
    const u32 *sound;
    const OskCsndWeapon *weapon;
    const OskCsndArmor *armor;
    const OskCsndRace *race;
    const OskCsndGround *ground;
    const OskCsndLand *land;
    const OskCsndStep *step;
    const u16 *havok; /* v2 */
    const u16 *seen;  /* v3 */
    const OskCsndImpact *impact;
    const OskCsndSpell *spell; /* v4 */
    const OskCsndLook *look;   /* v5 */
} T;

static u16 mat_of_crc(u32 crc);
static int fits(u32 off, u64 n, u64 elem, u64 size) { return off >= OSK_CSND_HEADER_V2 && (u64)off + n * elem <= size; }

void osk_strike_sounds_init(void) {
    if (T.h) return;
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(osk_path_key(OSK_CSND_KEY_PATH), &pak);
    if (!e || e->size < sizeof(OskCsndHeader)) return;
    u8 *b = (u8 *)malloc(e->size);
    if (!b) return;
    const OskCsndHeader *h = (const OskCsndHeader *)(const void *)b;
    const u64 z = e->size;
    if (osk_pak_read_sync(pak, e, 0, b, e->size) != (s64)e->size || h->magic != OSK_CSND_MAGIC || !h->version || h->version > OSK_CSND_VERSION ||
        !fits(h->matrix_offset, (u64)h->set_count * h->mat_count, 2, z) || !fits(h->sound_offset, h->sound_count, 4, z) ||
        !fits(h->weapon_offset, h->weapon_count, sizeof *T.weapon, z) || !fits(h->armor_offset, h->armor_count, sizeof *T.armor, z) ||
        !fits(h->race_offset, h->race_count, sizeof *T.race, z) || !fits(h->ground_offset, h->ground_count, sizeof *T.ground, z) ||
        !fits(h->land_offset, h->land_count, sizeof *T.land, z) || !fits(h->step_offset, h->step_count, sizeof *T.step, z)) {
        OSK_LOGW("sounds: combatsnd.osk not usable");
        free(b);
        return;
    }
    osk_mem_track(OSK_MEM_AUDIO, (ptrdiff_t)e->size);
    T.blob = b;
    T.h = h;
    T.matrix = (const u16 *)(const void *)(b + h->matrix_offset);
    T.sound = (const u32 *)(const void *)(b + h->sound_offset);
    T.weapon = (const OskCsndWeapon *)(const void *)(b + h->weapon_offset);
    T.armor = (const OskCsndArmor *)(const void *)(b + h->armor_offset);
    T.race = (const OskCsndRace *)(const void *)(b + h->race_offset);
    T.ground = (const OskCsndGround *)(const void *)(b + h->ground_offset);
    T.land = (const OskCsndLand *)(const void *)(b + h->land_offset);
    T.step = (const OskCsndStep *)(const void *)(b + h->step_offset);
    /* v1 headers are 92 bytes: their first section starts at 96, where havok_offset would be */
    T.havok = h->version >= 2u && fits(h->havok_offset, h->mat_count, 2, z) ? (const u16 *)(const void *)(b + h->havok_offset) : NULL;
    if (h->version >= 3u && fits(h->impact_matrix_offset, (u64)h->set_count * h->mat_count, 2, z) && fits(h->impact_offset, h->impact_count, sizeof *T.impact, z)) {
        T.seen = (const u16 *)(const void *)(b + h->impact_matrix_offset);
        T.impact = (const OskCsndImpact *)(const void *)(b + h->impact_offset);
    }
    if (T.seen && h->version >= 4u && fits(h->spell_offset, h->spell_count, sizeof *T.spell, z)) T.spell = (const OskCsndSpell *)(const void *)(b + h->spell_offset);
    if (T.seen && h->version >= 5u && fits(h->look_offset, h->look_count, sizeof *T.look, z)) T.look = (const OskCsndLook *)(const void *)(b + h->look_offset);
    OSK_LOGI("sounds: %u impact sets, %u weapons, %u steps", h->set_count, h->weapon_count, h->step_count);
}

/* The row with that key in its first word. */
static const void *row_of(const void *rows, u32 n, size_t stride, u32 key) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        const u8 *p = (const u8 *)rows + stride * mid;
        u32 k;
        memcpy(&k, p, 4);
        if (k == key) return p;
        if (k < key) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

#define UNARMED 0x000001F4u /* the WEAP that stands for bare fists */
const OskCsndWeapon *osk_strike_weapon(u32 form) {
    return T.h ? (const OskCsndWeapon *)row_of(T.weapon, T.h->weapon_count, sizeof *T.weapon, form ? form : UNARMED) : NULL;
}
const OskCsndRace *osk_strike_race(u32 form) {
    return T.h ? (const OskCsndRace *)row_of(T.race, T.h->race_count, sizeof *T.race, form) : NULL;
}
u16 osk_strike_armor_mat(u32 armo) {
    const OskCsndArmor *a = T.h ? (const OskCsndArmor *)row_of(T.armor, T.h->armor_count, sizeof *T.armor, armo) : NULL;
    return a ? a->mat : (u16)OSK_CSND_NONE;
}
u16 osk_strike_arrow_set(void) { return T.h ? T.h->arrow_set : (u16)OSK_CSND_NONE; }

void osk_strike_play(u16 sound, const f32 *pos, f32 gain) {
    if (!T.h || !sound || sound >= T.h->sound_count) return;
    const OskSoundDesc *d = osk_audio_find_desc(T.sound[sound]);
#ifdef OSK_HOST
    if (getenv("OSK_SOUND_TRACE")) OSK_LOGI("sounds: %08x%s at %.0f %.0f", (unsigned)T.sound[sound], d ? "" : " (none)", pos ? (double)pos[0] : 0.0, pos ? (double)pos[1] : 0.0);
#endif
    if (d) osk_audio_play_desc_once(d, pos, gain);
}
void osk_strike_object(u32 crc, u16 on, const f32 *pos, f32 gain) {
    if (!T.havok) return;
    const u16 m = mat_of_crc(crc);
    const u16 set = m != OSK_CSND_NONE ? T.havok[m] : (u16)OSK_CSND_NONE;
    if (set != OSK_CSND_NONE) osk_strike_hit(set, on, pos, gain);
}
void osk_strike_hit(u16 set, u16 mat, const f32 *pos, f32 gain) {
    if (T.h && set < T.h->set_count && mat < T.h->mat_count) osk_strike_play(T.matrix[(size_t)set * T.h->mat_count + mat], pos, gain);
}

u16 osk_strike_spell_set(u32 ipds) {
    const OskCsndSpell *s = T.spell && ipds ? (const OskCsndSpell *)row_of(T.spell, T.h->spell_count, sizeof *T.spell, ipds) : NULL;
    return s ? s->set : (u16)OSK_CSND_NONE;
}
const OskCsndLook *osk_strike_look(u16 look, u64 texture) {
    const u32 n = T.look ? T.h->look_count : 0;
    if (look) return look <= n ? &T.look[look - 1u] : NULL;
    for (u32 i = 0; i < n; i++) if (T.look[i].texture == texture) return &T.look[i];
    return NULL;
}
u16 osk_strike_blood_set(void) { return T.seen ? T.h->blood_set : (u16)OSK_CSND_NONE; }
int osk_strike_seen(void) { return T.seen != NULL; }
u32 osk_strike_hazard(const OskCsndImpact *k) { return k && T.h && T.h->version >= 6u ? k->hazard : 0u; }
const OskCsndImpact *osk_strike_impact(u16 set, u16 mat) {
    if (!T.seen || set >= T.h->set_count || mat >= T.h->mat_count) return NULL;
    const u16 i = T.seen[(size_t)set * T.h->mat_count + mat];
    return i && i < T.h->impact_count ? &T.impact[i] : NULL;
}

u16 osk_strike_feet(const OskCsndRace *r, int shod) {
    if (!T.h) return OSK_CSND_NONE;
    const u16 f = r ? r->feet : (u16)OSK_CSND_NONE;
    if (f == OSK_CSND_NONE) return T.h->feet_default;
    return f == T.h->feet_bare && shod ? T.h->feet_light : f;
}
u16 osk_strike_feet_ex(const OskCsndRace *r, int armor_weight) {
    return osk_strike_feet(r, armor_weight > 0 ? 1 : 0);
}
int osk_strike_step(u16 feet, u32 gait, const char *event, u16 mat, const f32 *pos, f32 gain) {
    if (!T.h || feet == OSK_CSND_NONE) return 0;
    const u64 key = ((u64)feet << 48) | ((u64)gait << 40) | osk_csnd_tag(event);
    u32 lo = 0, hi = T.h->step_count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        const OskCsndStep *s = &T.step[mid];
        if ((((u64)s->feet << 48) | ((u64)s->gait << 40) | s->tag) < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= T.h->step_count || T.step[lo].feet != feet || T.step[lo].gait != gait || T.step[lo].tag != osk_csnd_tag(event)) return 0;
    if (mat == OSK_CSND_NONE) mat = T.h->mat_dirt;
    osk_strike_hit(T.step[lo].set, mat, pos, gain);
    return 1;
}

/* Cobweb (MATT MaterialWeb, 0xEA88E143) is missing from the table of older data: it is what an arrow rips with AMBCobwebBreak. */
#define CRC_WEB 0xEA88E143u
#define SND_WEB 0x0008AF3Eu
static u16 mat_web(void) {
    for (u32 m = 0; T.h->arrow_set < T.h->set_count && m < T.h->mat_count; m++) {
        const u16 s = T.matrix[(size_t)T.h->arrow_set * T.h->mat_count + m];
        if (s && s < T.h->sound_count && T.sound[s] == SND_WEB) return (u16)m;
    }
    return OSK_CSND_NONE;
}
static u16 mat_of_crc(u32 crc) {
    const OskCsndGround *g = crc && T.h ? (const OskCsndGround *)row_of(T.ground, T.h->ground_count, sizeof *T.ground, crc) : NULL;
    if (!g && crc == CRC_WEB && T.h) return mat_web();
    return g ? (u16)g->mat : (u16)OSK_CSND_NONE;
}
u32 osk_strike_ground_crc(u16 mat) {
    for (u32 i = 0; T.h && mat != OSK_CSND_NONE && i < T.h->ground_count; i++)
        if (T.ground[i].mat == mat) return T.ground[i].crc;
    return 0;
}
u16 osk_strike_mat_of(const OskCollisionWorld *w, const OskRayHit *h) {
    if (!T.h) return OSK_CSND_NONE;
    if (!h->terrain) {
        if (!h->shape || h->tri == OSK_COL_TRI_NONE) return OSK_CSND_NONE;
        /* Compute bounded minimum shape size from header offsets instead of passing unbounded 0x7fffffffu. */
        u32 bound = h->shape->index_offset + h->shape->tri_count * 6u;
        if (h->shape->ext_offset) {
            const u32 ext_end = h->shape->ext_offset + 16u + h->shape->tri_count * 4u;
            if (ext_end > bound) bound = ext_end;
        }
        const u32 crc = osk_soundscape_colshape_material(h->shape, bound, h->tri);
        const u16 m = mat_of_crc(crc);
        /* What no MATT is called (webs over doorways, cages, puzzle doors) takes no blow: no sound, no sparks (TESV.exe 0x4fc340, 0x6e5d57) */
        return m == OSK_CSND_NONE && crc ? (u16)OSK_STRIKE_NOTHING : m;
    }
    const u64 key = osk_collision_terrain_texture(w, h->point[0], h->point[1]);
    u32 lo = 0, hi = key ? T.h->land_count : 0;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (T.land[mid].key == key) return (u16)T.land[mid].mat;
        if (T.land[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return OSK_CSND_NONE;
}
u16 osk_strike_plain(int terrain) { return !T.h ? (u16)OSK_CSND_NONE : terrain ? T.h->mat_dirt : T.h->mat_stone; }
u16 osk_strike_ground(const OskCollisionWorld *w, const f32 pos[3]) {
    OskRayHit h;
    const f32 o[3] = {pos[0], pos[1], pos[2] + 30.f}, d[3] = {0.f, 0.f, -1.f};
    if (!w || !T.h || !osk_collision_raycast(w, o, d, 70.f, &h)) return OSK_CSND_NONE;
    const u16 m = osk_strike_mat_of(w, &h);
    return m == OSK_STRIKE_NOTHING ? (u16)OSK_CSND_NONE : m;
}
