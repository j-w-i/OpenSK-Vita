/* What the Havok graphs of the props of doors.osk 'DRAN' (gates, bridges, chains, secret doors, traps) call their two
 * movements, and what is heard meanwhile. The table has one way there and one back ("open", "close"), without the words of
 * the graph ("Pull", "Trigger01", "Reset01") and without its sounds; scripts play those words. osk_prop_words_build puts
 * them before the sequences that are there. Rows go by the folder of the model's project. Header only, no state. */
#ifndef OSK_WORLD_PROP_WORDS_H
#define OSK_WORLD_PROP_WORDS_H

#include <math.h>
#include <string.h>

#include <osk/world_prop.h>

typedef struct OskPropWord {
    const char *folder, *word;
    u8 back, at_once; /* back: as "close", 2 = there and back at once; at_once: there already */
    struct { f32 at; const char *name; } ev[3]; /* at < 0 (-0 too): from the end */
} OskPropWord;
#define PW_S(x) "SoundPlay." x
#define PW_GATE(folder, a, b) {folder, "Open", 0, 0, {{0.f, PW_S(a)}}}, {folder, "Close", 1, 0, {{0.f, PW_S(b)}}}
#define PW_BRIDGE(folder, up, down, fall, at) {folder, "Raise", 1, 0, {{0.f, PW_S(up)}}}, {folder, "Lower", 0, 0, {{0.f, PW_S(down)}, {at, PW_S(fall)}}}
static const OskPropWord kOskPropWord[] = {
    PW_GATE("imperial/portcullis/", "DRSPortcullisGateOpen", "DRSPortcullisGateClose"),
    PW_GATE("imperial/portcullisslow/", "DRSPortcullisGateOpen", "DRSPortcullisGateClose"),
    PW_GATE("imperial/portculliskit/", "DRSPortcullisGateOpen", "DRSPortcullisGateClose"),
    PW_GATE("imperial/portcullissmall01/", "DRSPortcullisWoodGateOpen", "DRSPortcullisWoodGateClose"),
    PW_GATE("animated/portcullis/", "DRSIronNordicPortcullisGateOpen", "DRSIronNordicPortcullisGateClose"),
    PW_GATE("animated/portcullislarge/", "DRSIronNordicPortcullisGateOpen", "DRSIronNordicPortcullisGateClose"),
    PW_GATE("animated/tg05lockeddoor/", "DRSIronNordicPortcullisGateOpen", "DRSIronNordicPortcullisGateClose"),
    PW_GATE("animated/rmsmdoor01/", "DRSStoneSecretSlideOpen", "DRSStoneSecretSlideClose"),
    PW_GATE("animated/nortempleentrancehalldoor/", "DRSStoneMagicLabyrinthianOpen", "DRSStoneMagicLabyrinthianClose"),
    PW_GATE("common/commonshelfsecretdoor01/", "DRSBookshelfSecretDoorOpen", "DRSBookshelfSecretDoorClose"),
    PW_GATE("animated/mausoleum/", "DRSThievesGuildMausoleumOpen3D", "DRSThievesGuildMausoleumClose3D"),
    {"nightingale/nhsecentrance01/", "Open", 0, 0, {{0.f, PW_S("DRSTG08AStoneSecretDoorOpen")}}},
    {"statues/altarofmolagbal/", "Down", 0, 0, {{0.f, PW_S("TRPMolagBalOpen")}}},
    {"statues/altarofmolagbal/", "Up", 1, 0, {{0.f, PW_S("TRPMolagBalClose")}}},
    {"animated/blackreachentrance/", "Down", 0, 0, {{0.f, PW_S("OBJDwarvenMechanismStairsFall")}}},
    {"animated/dwecenturionambush/", "Trigger01", 0, 0, {{0.f, NULL}}},
    {"pipes/valves/", "Trigger01", 0, 0, {{0.f, NULL}}},
    {"pipes/valves/", "Trigger02", 1, 0, {{0.f, NULL}}},
    PW_BRIDGE("skyhaventemple/retractablebridge/", "DRSRetractableBridgeStoneUp", "DRSRetractableBridgeStoneDownA", "DRSRetractableBridgeStoneDownB", 5.f),
    PW_BRIDGE("clutter/retractablebridge/", "DRSRetractableBridgeWoodUp", "DRSRetractableBridgeWoodDownA", "DRSRetractableBridgeWoodDownB", 1.667f),
    {"levers/pullbar/", "Pull", 0, 0, {{0.f, PW_S("OBJPullBar")}}}, /* (and back, all in one) */
    {"levers/pullchain/", "Pull", 0, 0, {{0.f, PW_S("OBJPullChainDown")}, {.332f, PW_S("OBJPullChainUp")}}},
    {"levers/pullchainanim/", "Pull", 0, 0, {{0.f, PW_S("OBJPullChainDown")}, {.321f, "ObjectActivated"}, {.332f, PW_S("OBJPullChainUp")}}},
    {"levers/pullchainanim/", "PlayerPull", 0, 0, {{0.f, PW_S("OBJPullChainDown")}, {.332f, PW_S("OBJPullChainUp")}}},
    /* (the caps of the pipes Dwarven spiders come out of) */
    {"dwemer/pipes/spiderexit", "Exit", 2, 0, {{0.f, NULL}}},
    {"traps/riggedrockfall/", "Break", 0, 0, {{0.f, NULL}}},
    {"traps/beartrap/", "StartOpen", 0, 1, {{0.f, NULL}}},
    {"traps/beartrap/", "Reset01", 0, 0, {{0.f, PW_S("TRPBearTrapReset")}}},
    {"traps/beartrap/", "Trigger01", 1, 0, {{0.f, PW_S("TRPBearTrapFire")}}},
    {"traps/doordeadbolt", "Down", 0, 0, {{0.f, PW_S("DRSWoodDeadboltDown")}}},
    {"traps/doordeadbolt", "Up", 1, 0, {{0.f, PW_S("DRSWoodDeadboltUp")}}},
    {"traps/dwecollapsingbalcony/", "Down", 0, 0, {{0.f, PW_S("QSTTG08BBalconyCollapse")}}},
    {"traps/gargoyleheadtrap01/", "Down", 0, 0, {{0.f, PW_S("QSTDB05GargoyleFall")}}},
    {"traps/leantotrap/", "Raise", 1, 0, {{0.f, PW_S("TRPRockfallChuteCloseSD")}}},
    {"traps/leantotrap/", "Lower", 0, 0, {{0.f, PW_S("TRPRockfallChuteOpenA")}, {.021f, PW_S("TRPRockfallChuteReleaseSD")}, {.324f, PW_S("TRPRockfallChuteOpenB")}}},
    {"traps/leantotrap/", "StartLowered", 0, 1, {{0.f, NULL}}},
    {"traps/pedestaltrap/", "Down", 0, 0, {{0.f, PW_S("TRPPressurePlateDown")}}},
    {"traps/pedestaltrap/", "Up", 1, 0, {{0.f, PW_S("TRPPressurePlateUp")}}},
    {"traps/pistontrap/", "Up", 1, 0, {{0.f, PW_S("TRPDwemerPistonOut")}}},
    {"traps/pistontrap/", "Down", 0, 0, {{0.f, PW_S("TRPDwemerPistonReset")}}},
    {"traps/pistontrap/", "StartUp", 1, 1, {{0.f, NULL}}},
};
#define OSK_PROP_WORDS (sizeof kOskPropWord / sizeof kOskPropWord[0])
#undef PW_S
#undef PW_GATE
#undef PW_BRIDGE

static inline const OskPropWord *osk_prop_word(const char *project, const char *word) {
    for (u32 i = 0; project && i < OSK_PROP_WORDS; i++)
        if (strstr(project, kOskPropWord[i].folder) && (!word || !strcasecmp(kOskPropWord[i].word, word))) return &kOskPropWord[i];
    return NULL;
}
/* The payload `old` with the words of `project` before its own sequences; returns its size, 0 = it has none. mem NULL: only
 * the size. mem is 4-aligned. */
static inline u32 osk_prop_words_build(const void *old, const char *project, void *mem, u32 cap) {
    const OskPropAnimHeader *o = (const OskPropAnimHeader *)old;
    const OskPropWord *w[8];
    const OskPropSeq *way[2] = {NULL, NULL};
    u32 n = 0;
    if (!o || !osk_prop_word(project, NULL)) return 0;
    const u8 *a = (const u8 *)old;
    const OskPropSeq *os = (const OskPropSeq *)(const void *)(a + o->seq_offset);
    for (u32 i = 0; i < o->seq_count; i++) {
        const char *s = (const char *)a + o->names_offset + os[i].name;
        if (!strcasecmp(s, "open")) way[0] = &os[i];
        if (!strcasecmp(s, "close")) way[1] = &os[i];
    }
    OskPropAnimHeader h = *o;
    for (u32 i = 0; i < OSK_PROP_WORDS && n < 8; i++) {
        const OskPropWord *r = &kOskPropWord[i];
        if (!strstr(project, r->folder) || !way[r->back & 1u]) continue;
        w[n++] = r;
        h.names_size += (u32)strlen(r->word) + 1u;
        if (r->at_once) h.track_count += way[r->back]->track_count, h.key_count += way[r->back]->track_count;
        if (r->back == 2) {
            const OskPropTrack *t = (const OskPropTrack *)(const void *)(a + o->track_offset) + way[0]->track_first;
            h.track_count += way[0]->track_count;
            for (u32 k = 0; k < way[0]->track_count; k++) h.key_count += 2u * t[k].key_count;
        }
        for (u32 k = 0; k < 3 && r->ev[k].name; k++) h.text_count++, h.names_size += (u32)strlen(r->ev[k].name) + 1u;
    }
    if (!n) return 0;
    h.seq_count += n;
    h.seq_offset = (u32)sizeof h;
    h.track_offset = h.seq_offset + h.seq_count * (u32)sizeof(OskPropSeq);
    h.key_offset = h.track_offset + h.track_count * (u32)sizeof(OskPropTrack);
    h.text_offset = h.key_offset + h.key_count * (u32)sizeof(OskPropKey);
    h.names_offset = h.text_offset + h.text_count * (u32)sizeof(OskPropTextKey);
    h.names_size = (h.names_size + 3u) & ~3u;
    h.total_size = h.names_offset + h.names_size;
    if (!mem) return h.total_size;
    if (cap < h.total_size) return 0;
    u8 *b = (u8 *)mem;
    memset(b, 0, h.total_size);
    memcpy(b, &h, sizeof h);
    OskPropSeq *sq = (OskPropSeq *)(void *)(b + h.seq_offset);
    OskPropTrack *tr = (OskPropTrack *)(void *)(b + h.track_offset);
    OskPropKey *kk = (OskPropKey *)(void *)(b + h.key_offset);
    OskPropTextKey *tk = (OskPropTextKey *)(void *)(b + h.text_offset);
    char *nm = (char *)b + h.names_offset;
    memcpy(sq + n, os, o->seq_count * sizeof *sq);
    memcpy(tr, a + o->track_offset, o->track_count * sizeof *tr);
    memcpy(kk, a + o->key_offset, o->key_count * sizeof *kk);
    memcpy(tk, a + o->text_offset, o->text_count * sizeof *tk);
    memcpy(nm, a + o->names_offset, o->names_size);
    u32 nt = o->track_count, nk = o->key_count, nx = o->text_count, nn = o->names_size;
    for (u32 i = 0; i < n; i++) {
        const OskPropSeq *from = way[w[i]->back & 1u];
        const u32 wl = (u32)strlen(w[i]->word) + 1u;
        sq[i] = *from;
        sq[i].name = nn, sq[i].text_first = nx, sq[i].text_count = 0;
        memcpy(nm + nn, w[i]->word, wl), nn += wl;
        if (w[i]->at_once) {
            sq[i].duration = 0.f, sq[i].track_first = nt;
            for (u32 k = 0; k < from->track_count; k++) {
                tr[nt] = tr[from->track_first + k];
                if (tr[nt].key_count) kk[nk] = kk[tr[nt].key_first + tr[nt].key_count - 1u], kk[nk].t = 0.f, tr[nt].key_first = nk++, tr[nt].key_count = 1;
                nt++;
            }
        }
        if (w[i]->back == 2) {
            sq[i].duration = 2.f * from->duration, sq[i].track_first = nt;
            for (u32 k = 0; k < from->track_count; k++, nt++) {
                const OskPropTrack t = tr[from->track_first + k];
                tr[nt] = t, tr[nt].key_first = nk, tr[nt].key_count = 2u * t.key_count;
                for (u32 j = 0; j < t.key_count; j++) {
                    kk[nk + j] = kk[nk + 2u * t.key_count - 1u - j] = kk[t.key_first + j];
                    kk[nk + 2u * t.key_count - 1u - j].t = sq[i].duration - kk[t.key_first + j].t;
                }
                nk += 2u * t.key_count;
            }
        }
        for (u32 k = 0; k < 3 && w[i]->ev[k].name; k++) {
            const u32 el = (u32)strlen(w[i]->ev[k].name) + 1u;
            const f32 at = signbit(w[i]->ev[k].at) ? from->duration + w[i]->ev[k].at : w[i]->ev[k].at;
            tk[nx].t = at < from->duration ? at : from->duration, tk[nx++].name = nn, sq[i].text_count++;
            memcpy(nm + nn, w[i]->ev[k].name, el), nn += el;
        }
    }
    return h.total_size;
}
#endif
