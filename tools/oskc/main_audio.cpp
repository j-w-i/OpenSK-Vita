// osk-audio: Skyrim sounds, music and voices -> sounds.osk / music.osk / voices.osk (IMA ADPCM).
// --slice-voices (H3): voices_generic.osk = every voice line somebody in the game can speak (voice_select.h;
// --slice-location: only the people around a place), minus the files already in voices.osk, same codec/rate as voices.osk.
// --quest-pak voices_quests.osk: the quests' lines go to a pak of their own, so that neither passes 2 GB.
#include "plugin_list.h"
#include "audio_encode.h"
#include "bsa.h"
#include "common/pak_writer.h"
#include "pak_read.h"
#include "sound_records.h"
#include "voice_select.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <thread>
#include <unordered_set>

using namespace oskaud;

namespace {

struct Options {
    std::string data, out, ffmpeg = "ffmpeg", lang;
    u32 sfx_rate = 32000, music_rate = 22050, voice_rate = 22050;
    int beam = 4;
    unsigned jobs = 0;
    bool sounds = true, music = true, voices = true, all_voices = false;
    std::vector<std::string> prefixes;  // restrict sources to these path prefixes
    std::vector<std::string> voice_quests = {"dialogueriverwood", "dialoguewhiterun", "mq101", "mq102", "mq103",
                                             "freeformriverwood"};
    std::vector<std::string> voice_prefixes;
    // issue #4: the shouts' words (VoicePowers quest lines) of the creatures that shout: dragons and draugr
    // (Helgen's Alduin, Bleak Falls Barrow). Taken besides --voice-quest, with the player's: the VoicePowers lines of the
    // playable races' default voice types (RACE VTCK, SoundRecords::player_voice_types).
    std::vector<std::string> shout_voices = {"crdragonvoice", "cruniquealduin", "cruniqueodahviing",
                                             "cruniquepaarthurnax", "crdraugrvoice"};
    // --slice-voices
    bool slice = false, dry_run = false, slice_lip = false;
    double budget_mb = 0; // --budget-mb: cap on the slice pak's sound payload bytes (0 = none)
    std::string records, actor_records, slice_pak = "voices_generic.osk", quest_pak;
    std::vector<std::string> exclude_paks, slice_locations;
};

enum class Kind { Sound, Music, Voice };

struct FileInfo {  // from descriptors
    bool any_3d = false, any_ref = false, loop = false;
};

struct Result {
    std::vector<u8> sound, lip;
    std::string error;
    u64 source_bytes = 0;
    double seconds = 0, signal = 0, noise = 0;
    u32 rate = 0, channels = 0;
    bool looped = false;
};

struct Stats {
    size_t files = 0, failed = 0, loops = 0, lips = 0, over_budget = 0;
    u64 over_budget_source = 0;
    u64 source = 0, output = 0, lip_bytes = 0;
    double seconds = 0, signal = 0, noise = 0, wall = 0;
    std::map<std::string, size_t> shapes;  // "rate/channels" -> count
};

std::string lower(std::string s) {
    for (auto &c : s) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    return s;
}

bool starts_with(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string &s, const char *p) {
    size_t n = std::strlen(p);
    return s.size() >= n && !s.compare(s.size() - n, n, p);
}

// Stereo is kept only for sounds that are never positioned.
bool keep_stereo(const std::string &path, const FileInfo *fi) {
    if (fi && fi->any_ref) return !fi->any_3d;
    return starts_with(path, "sound/fx/amb") || starts_with(path, "sound/fx/ui/") || starts_with(path, "sound/fx/mus/");
}

Result convert(const Options &o, const oska::BsaSet &bsa, const std::string &path, Kind kind, const FileInfo *fi) {
    Result r;
    std::vector<u8> bytes;
    if (!bsa.extract(path, bytes, &r.error)) return r;
    r.source_bytes = bytes.size();
    const u8 *data = bytes.data();
    size_t size = bytes.size();
    if (ends_with(path, ".fuz")) {
        const u8 *lip, *xwm;
        size_t lip_n, xwm_n;
        if (!split_fuz(data, size, &lip, &lip_n, &xwm, &xwm_n)) {
            r.error = "bad FUZ";
            return r;
        }
        r.lip.assign(lip, lip + lip_n);
        data = xwm;
        size = xwm_n;
    }
    Pcm pcm;
    if (size >= 12 && !std::memcmp(data + 8, "XWMA", 4)) {
        if (!ffmpeg_decode_xwm(o.ffmpeg, data, size, pcm, &r.error)) return r;
    } else if (!parse_wav(data, size, pcm, &r.error)) {
        return r;
    }
    if (fi && fi->loop && !pcm.looped) {  // the descriptor loops the whole file
        pcm.looped = true;
        pcm.loop_start = 0;
        pcm.loop_end = pcm.frames();
    }
    u32 cap = kind == Kind::Music ? o.music_rate : kind == Kind::Voice ? o.voice_rate : o.sfx_rate;
    if (kind == Kind::Voice || (kind == Kind::Sound && !keep_stereo(path, fi))) downmix_mono(pcm);
    if (pcm.rate > cap) resample(pcm, cap);  // never upsample
    u8 flags = 0;
    if (kind == Kind::Music) flags |= OSK_SOUND_F_STREAM;
    if ((u64)pcm.samples.size() / 2 > 192 * 1024) flags |= OSK_SOUND_F_STREAM;
    r.sound = build_sound(pcm, flags, o.beam);
    Pcm back;
    if (!decode_sound(r.sound.data(), r.sound.size(), back)) {
        r.error = "round trip failed";
        r.sound.clear();
        return r;
    }
    error_energy(pcm.samples, back.samples, &r.signal, &r.noise);
    r.seconds = (double)pcm.frames() / pcm.rate;
    r.rate = pcm.rate;
    r.channels = pcm.channels;
    r.looped = pcm.looped;
    return r;
}

bool convert_pack(const Options &o, const oska::BsaSet &bsa, const std::vector<std::string> &paths, Kind kind,
                  const std::unordered_map<std::string, FileInfo> &info, const std::string &pak_name,
                  const std::vector<u8> *bank, Stats &st, FILE *log, u64 budget = 0, bool keep_lip = true) {
    auto t0 = std::chrono::steady_clock::now();
    osk::PakWriter pak;
    const std::string pak_path = o.out + "/" + pak_name;
    if (!pak.open(pak_path)) {
        std::fprintf(stderr, "cannot write %s\n", pak_path.c_str());
        return false;
    }
    if (bank) pak.add(OSK_SOUND_BANK_KEY, OSK_ASSET_RECORDS, bank->data(), bank->size(), "sound-descriptor-bank");
    const unsigned jobs = o.jobs ? o.jobs : std::max(1u, std::thread::hardware_concurrency());
    const size_t batch = jobs * 8;
    for (size_t first = 0; first < paths.size(); first += batch) {
        size_t n = std::min(batch, paths.size() - first);
        std::vector<Result> results(n);
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        for (unsigned j = 0; j < jobs; j++)
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < n;) {
                    const std::string &p = paths[first + i];
                    auto fi = info.find(p);
                    results[i] = convert(o, bsa, p, kind, fi == info.end() ? nullptr : &fi->second);
                }
            });
        for (auto &t : pool) t.join();
        for (size_t i = 0; i < n; i++) {
            const std::string &p = paths[first + i];
            Result &r = results[i];
            if (r.sound.empty()) {
                st.failed++;
                std::fprintf(log, "FAILED %s: %s\n", p.c_str(), r.error.c_str());
                continue;
            }
            if (budget && st.output + r.sound.size() > budget) { // paths come in priority order: drop the tail
                st.over_budget++;
                st.over_budget_source += r.source_bytes;
                std::fprintf(log, "OVER BUDGET %s\n", p.c_str());
                continue;
            }
            if (!pak.add(osk_path_key(p.c_str()), OSK_ASSET_SOUND, r.sound.data(), r.sound.size(), p)) {
                std::fprintf(log, "FAILED %s: duplicate key or write error\n", p.c_str());
                st.failed++;
                continue;
            }
            if (keep_lip && !r.lip.empty()) {
                std::string lip = p.substr(0, p.size() - 4) + ".lip";
                pak.add(osk_path_key(lip.c_str()), OSK_ASSET_RAW, r.lip.data(), r.lip.size(), lip);
                st.lips++;
                st.lip_bytes += r.lip.size();
            }
            st.files++;
            st.loops += r.looped;
            st.source += r.source_bytes;
            st.output += r.sound.size();
            st.seconds += r.seconds;
            st.signal += r.signal;
            st.noise += r.noise;
            st.shapes[std::to_string(r.rate) + " Hz x" + std::to_string(r.channels)]++;
        }
    }
    bool ok = pak.finish();
    st.wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

void report(FILE *f, const char *name, const Stats &s) {
    std::fprintf(f, "%s: %zu files, %zu failed, %.0f s of audio, source %.1f MB -> %.1f MB ADPCM", name, s.files,
                 s.failed, s.seconds, s.source / 1e6, s.output / 1e6);
    if (s.lips) std::fprintf(f, " + %zu lip payloads %.1f MB", s.lips, s.lip_bytes / 1e6);
    if (s.over_budget) std::fprintf(f, ", %zu files over budget (source %.1f MB) left out", s.over_budget, s.over_budget_source / 1e6);
    std::fprintf(f, ", %zu looping, SNR %.1f dB, wall %.1f s\n", s.loops,
                 s.noise > 0 ? 10 * std::log10(s.signal / s.noise) : 0.0, s.wall);
    for (const auto &kv : s.shapes) std::fprintf(f, "    %-14s %zu\n", kv.first.c_str(), kv.second);
}

// A few damaged files (a mod's, an old archive's) must not stop a conversion, but a pack that lost a real part of its
// files must not pass for a good one: the game would be silent without a word from the installer.
bool too_many_failed(const char *name, const Stats &s) {
    if (!s.failed) return false;
    const bool bad = s.failed * 50 > s.files + s.failed;  // over 2 %
    std::fprintf(stderr, "%s: %s: %zu of %zu files could not be converted\n", name, bad ? "error" : "warning", s.failed,
                 s.files + s.failed + s.over_budget);
    return bad;
}

int usage() {
    std::fprintf(stderr,
                 "usage: osk-audio --data <Skyrim/Data> --out <dir> [options]\n"
                 "  --only sounds|music|voices     (repeatable; default all three)\n"
                 "  --prefix <p>                   only sources under this path (repeatable)\n"
                 "  --voice-quest <editor-id-pfx>  replaces the default Helgen/Riverwood/Whiterun set\n"
                 "                                 (dragon, draugr and player VoicePowers shout words are always taken)\n"
                 "  --voice-prefix <path-pfx>      additionally take voice files under this path\n"
                 "  --all-voices\n"
                 "  --sfx-rate N (32000) --music-rate N (22050) --voice-rate N (22050)   maximum rates\n"
                 "  --beam N (4)  --jobs N  --ffmpeg <path>\n"
                 "  --lang <language>              also that language's archives (Skyrim - Voices_German.bsa ...), if any\n"
                 "everybody's voices: osk-audio --data <Data> --out <dir> --slice-voices --records <records.osk>\n"
                 "  [--actor-records <actor_records.osk>] [--exclude-pak <voices.osk>]... [--slice-location <LCTN edid>]...\n"
                 "  (the whole game's people; with locations, only those of that slice)\n"
                 "  [--slice-pak voices_generic.osk] [--quest-pak voices_quests.osk] [--budget-mb N] [--lip] [--dry-run]   writes <dir>/<slice-pak> (temp + rename)\n"
                 "  priority when over budget: the main quest, then other quests, then general talk; --quest-pak: the first two apart\n");
    return 2;
}

// --slice-voices: select from the records, drop files the archives lack or the excluded paks already hold, convert.
int run_slice(const Options &o) {
    auto t0 = std::chrono::steady_clock::now();
    std::string err;
    VoiceSelectConfig vc;
    vc.records = o.records;
    vc.actor_records = o.actor_records;
    vc.locations = o.slice_locations; // none = the whole game
    oska::BsaSet bsa;
    if (!bsa.open_data_dir(o.data, {"Voices"}, &err, {"VoicesExtra"}, o.lang)) {
        std::fprintf(stderr, "BSA: %s\n", err.c_str());
        return 1;
    }
    vc.exists = [&](const std::string &p) { return bsa.find(p) != nullptr; };
    VoiceSelectResult sel;
    if (!select_slice_voices(vc, sel, &err)) {
        std::fprintf(stderr, "voices: %s\n", err.c_str());
        return 1;
    }
    std::vector<std::unique_ptr<oska::PakReader>> excl;
    for (const auto &p : o.exclude_paks) {
        excl.emplace_back(new oska::PakReader);
        if (!excl.back()->open(p, &err)) {
            std::fprintf(stderr, "exclude pak %s: %s\n", p.c_str(), err.c_str());
            return 1;
        }
    }
    std::vector<std::string> paths, tags;
    size_t not_in_archive = 0, excluded = 0;
    u64 source_bytes = 0;
    std::map<std::string, std::pair<size_t, u64>> per_vt; // voice type dir -> files, source bytes
    for (size_t i = 0; i < sel.paths.size(); i++) {
        const std::string &p = sel.paths[i];
        const auto *f = bsa.find(p);
        if (!f) { not_in_archive++; continue; }
        u64 key = osk_path_key(p.c_str());
        bool have = false;
        for (const auto &x : excl) have |= x->find(key) != nullptr;
        if (have) { excluded++; continue; }
        paths.push_back(p);
        tags.push_back(sel.tags[i]);
        u64 sz = f->size; // stored size (voice BSAs are uncompressed)
        source_bytes += sz;
        size_t a = p.find('/', 12), b = a == std::string::npos ? a : p.find('/', a + 1);
        auto &e = per_vt[b == std::string::npos ? "?" : p.substr(a + 1, b - a - 1)];
        e.first++;
        e.second += sz;
    }
    // priority order (the budget drops the tail): the main quest, then the guilds' and all other quests, then what people
    // say to anybody (greetings, guards, favours, creatures)
    size_t quest_lines = 0;
    {
        auto prio = [](const std::string &tag) {
            static const char *talk[] = {"dialogue", "creature", "wi", "bard", "voicepowers", "favor", "freeform", "relationship",
                                         "generic", "rent", "hireling", "services", "crime", "-", "?"};
            const std::string q = lower(tag);
            if (starts_with(q, "mq")) return 0;
            for (const char *x : talk)
                if (starts_with(q, x)) return 2;
            return 1;
        };
        std::vector<size_t> idx(paths.size());
        for (size_t i = 0; i < idx.size(); i++) idx[i] = i;
        std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return prio(tags[a]) < prio(tags[b]); });
        std::vector<std::string> p2, t2;
        for (size_t i : idx) quest_lines += prio(tags[i]) < 2;
        for (size_t i : idx) { p2.push_back(paths[i]); t2.push_back(tags[i]); }
        paths.swap(p2);
        tags.swap(t2);
    }
    FILE *log = std::fopen((o.out + "/" + o.slice_pak + "_report.txt").c_str(), "w");
    if (!log) return 1;
    for (FILE *f : {stdout, log}) {
        std::fprintf(f, "%s", sel.report.c_str());
        std::fprintf(f, "files: %zu candidates, %zu not in the archives, %zu already in excluded paks, %zu to convert "
                        "(source %.1f MB FUZ)\n",
                     sel.paths.size(), not_in_archive, excluded, paths.size(), source_bytes / 1e6);
        for (const auto &kv : per_vt)
            std::fprintf(f, "    %-28s %6zu files %8.1f MB source\n", kv.first.c_str(), kv.second.first, kv.second.second / 1e6);
        std::map<char, std::pair<size_t, u64>> per_class;
        for (size_t i = 0; i < paths.size(); i++) {
            auto &e = per_class[tags[i].empty() ? 'N' : tags[i].back()];
            e.first++;
            e.second += bsa.find(paths[i])->size;
        }
        std::fprintf(f, "by owning quest (S start-game, E story manager, O other, N none):");
        for (const auto &kv : per_class)
            std::fprintf(f, " %c %zu files %.1f MB;", kv.first, kv.second.first, kv.second.second / 1e6);
        std::fprintf(f, "\n");
    }
    {
        FILE *lst = std::fopen((o.out + "/" + o.slice_pak + "_list.txt").c_str(), "w");
        if (lst) {
            for (size_t i = 0; i < paths.size(); i++) std::fprintf(lst, "%s %s %u\n", paths[i].c_str(), tags[i].c_str(), bsa.find(paths[i])->size);
            std::fclose(lst);
        }
    }
    if (o.dry_run) {
        std::fclose(log);
        return 0;
    }
    struct Part { std::string pak; std::vector<std::string> paths; };
    std::vector<Part> parts;
    if (o.quest_pak.empty()) quest_lines = 0;
    else parts.push_back({o.quest_pak, {paths.begin(), paths.begin() + (std::ptrdiff_t)quest_lines}});
    parts.push_back({o.slice_pak, {paths.begin() + (std::ptrdiff_t)quest_lines, paths.end()}});
    const std::unordered_map<std::string, FileInfo> none;
    u64 budget = (u64)(o.budget_mb * 1e6), used = 0;
    bool ok = true;
    for (const Part &p : parts) {
        Stats st;
        // 0 means no budget: when the first pak has used all of it, one byte is left for the second
        const u64 left = budget ? std::max<u64>(1, budget - std::min(budget, used)) : 0;
        ok = ok && convert_pack(o, bsa, p.paths, Kind::Voice, none, p.pak + ".tmp", nullptr, st, log, left, o.slice_lip);
        used += st.output;
        report(stdout, p.pak.c_str(), st);
        report(log, p.pak.c_str(), st);
        if (ok && too_many_failed(p.pak.c_str(), st)) ok = false;
    }
    std::fclose(log);
    for (const Part &p : parts) { // all of them or none
        const std::string file = o.out + "/" + p.pak;
        if (!ok) {
            std::remove((file + ".tmp").c_str());
            continue;
        }
        if (std::rename((file + ".tmp").c_str(), file.c_str()) != 0) {
            std::fprintf(stderr, "cannot publish %s\n", p.pak.c_str());
            ok = false;
            continue;
        }
        struct stat sb;
        if (!stat(file.c_str(), &sb))
            std::printf("%s: %.1f MB on disk, %.1f s wall\n", p.pak.c_str(), sb.st_size / 1e6,
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    if (!ok) return 1;
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    Options o;
    bool only = false, own_quests = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto value = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--data") o.data = value();
        else if (a == "--out") o.out = value();
        else if (a == "--ffmpeg") o.ffmpeg = value();
        else if (a == "--lang") o.lang = value();
        else if (a == "--only") {
            if (!only) o.sounds = o.music = o.voices = false;
            only = true;
            std::string v = value();
            if (v == "sounds") o.sounds = true;
            else if (v == "music") o.music = true;
            else if (v == "voices") o.voices = true;
            else return usage();
        } else if (a == "--prefix") o.prefixes.push_back(lower(value()));
        else if (a == "--voice-quest") {
            if (!own_quests) o.voice_quests.clear();
            own_quests = true;
            o.voice_quests.push_back(lower(value()));
        } else if (a == "--voice-prefix") o.voice_prefixes.push_back(lower(value()));
        else if (a == "--all-voices") o.all_voices = true;
        else if (a == "--sfx-rate") o.sfx_rate = (u32)std::atoi(value().c_str());
        else if (a == "--music-rate") o.music_rate = (u32)std::atoi(value().c_str());
        else if (a == "--voice-rate") o.voice_rate = (u32)std::atoi(value().c_str());
        else if (a == "--beam") o.beam = std::atoi(value().c_str());
        else if (a == "--jobs") o.jobs = (unsigned)std::atoi(value().c_str());
        else if (a == "--slice-voices") o.slice = true;
        else if (a == "--dry-run") o.dry_run = true;
        else if (a == "--records") o.records = value();
        else if (a == "--actor-records") o.actor_records = value();
        else if (a == "--exclude-pak") o.exclude_paks.push_back(value());
        else if (a == "--slice-location") o.slice_locations.push_back(value());
        else if (a == "--slice-pak") o.slice_pak = value();
        else if (a == "--quest-pak") o.quest_pak = value();
        else if (a == "--budget-mb") o.budget_mb = std::atof(value().c_str());
        else if (a == "--lip") o.slice_lip = true;
        else return usage();
    }
    if (o.data.empty() || o.out.empty()) return usage();
    for (u32 rate : {o.sfx_rate, o.music_rate, o.voice_rate})
        if (rate < 8000 || rate > 48000) return usage();
    mkdir(o.out.c_str(), 0755);
    if (o.slice) return o.records.empty() ? usage() : run_slice(o);

    std::string err;
    oska::BsaSet bsa;
    if (!bsa.open_data_dir(o.data, {"Sounds", "Voices"}, &err, {"VoicesExtra"}, o.lang)) {
        std::fprintf(stderr, "BSA: %s\n", err.c_str());
        return 1;
    }
    osk::esm::LoadOrder lo;
    for (const std::string &pl : osk::esm::default_plugins(o.data))  // OSKC_PLUGINS (DLC / mods) or Skyrim + Update
        if (!lo.add_file(o.data + "/" + pl, &err)) {
            std::fprintf(stderr, "ESM: %s\n", err.c_str());
            return 1;
        }
    if (!lo.build(&err)) {
        std::fprintf(stderr, "ESM: %s\n", err.c_str());
        return 1;
    }
    SoundRecords records = read_sound_records(lo);

    std::unordered_map<std::string, FileInfo> info;
    for (const auto &d : records.descriptors)
        for (const auto &f : d.files) {
            FileInfo &fi = info[f];
            fi.any_ref = true;
            fi.any_3d |= (d.d.flags & OSK_SDESC_3D) != 0;
            fi.loop |= (d.d.flags & OSK_SDESC_LOOP) != 0;
        }

    auto wanted = [&](const std::string &p) {
        if (o.prefixes.empty()) return true;
        for (const auto &x : o.prefixes)
            if (starts_with(p, x)) return true;
        return false;
    };
    std::vector<std::string> sounds, music, voices;
    for (const auto &p : bsa.list("sound/")) {
        if (ends_with(p, ".fuz")) {
            if (!o.voices || !wanted(p)) continue;
            bool take = o.all_voices;
            for (const auto &x : o.voice_prefixes) take |= starts_with(p, x);
            // sound/voice/<plugin>/<voicetype>/<quest>_<topic>_<infoid:8>_<n>.fuz
            if (!take) {
                size_t dir = p.find('/', 12);  // after "sound/voice/"
                size_t last = p.rfind('_');
                if (starts_with(p, "sound/voice/") && dir != std::string::npos && last != std::string::npos &&
                    last >= 8) {
                    std::string plugin = p.substr(12, dir - 12);
                    u32 id = (u32)std::strtoul(p.substr(last - 8, 8).c_str(), nullptr, 16) & 0xffffff;
                    for (const auto &pl : lo.plugins()) {
                        if (lower(pl->name) != plugin) continue;
                        auto q = records.info_quest.find(((u32)pl->load_index << 24) | id);
                        if (q == records.info_quest.end()) break;
                        std::string quest = lower(q->second);
                        for (const auto &x : o.voice_quests) take |= starts_with(quest, x);
                        if (starts_with(quest, "voicepowers")) {
                            const size_t vt = p.find('/', dir + 1);
                            const std::string type = vt == std::string::npos ? "" : p.substr(dir + 1, vt - dir - 1);
                            for (const auto &x : o.shout_voices) take |= type == x;
                            for (const auto &x : records.player_voice_types) take |= type == x; // the player's
                        }
                        break;
                    }
                }
            }
            if (take) voices.push_back(p);
        } else if (o.sounds && wanted(p) && (ends_with(p, ".wav") || ends_with(p, ".xwm"))) {
            sounds.push_back(p);
        }
    }
    if (o.music)
        for (const auto &p : bsa.list("music/"))
            if (wanted(p) && (ends_with(p, ".xwm") || ends_with(p, ".wav"))) music.push_back(p);

    FILE *log = std::fopen((o.out + "/audio_report.txt").c_str(), "w");
    if (!log) return 1;
    std::fprintf(log, "osk-audio: rate caps sfx %u / music %u / voice %u Hz, beam %d\n", o.sfx_rate, o.music_rate,
                 o.voice_rate, o.beam);
    std::printf("selected: %zu sounds, %zu music, %zu voices; %zu descriptors, %zu SOUN aliases\n", sounds.size(),
                music.size(), voices.size(), records.descriptors.size(), records.aliases.size());

    size_t failed = 0;
    bool incomplete = false;
    auto run = [&](bool enabled, const std::vector<std::string> &paths, Kind kind, const char *pak,
                   const std::vector<u8> *bank) {
        if (!enabled) return true;
        Stats st;
        if (!convert_pack(o, bsa, paths, kind, info, pak, bank, st, log)) return false;
        report(stdout, pak, st);
        report(log, pak, st);
        failed += st.failed;
        incomplete |= too_many_failed(pak, st);
        return true;
    };

    // The bank lists only files that exist in the archives (independent of --prefix).
    size_t missing = 0;
    std::vector<u8> bank = build_sound_bank(
        records, [](void *u, const std::string &p) { return static_cast<oska::BsaSet *>(u)->find(p) != nullptr; }, &bsa,
        &missing);
    std::fprintf(log, "descriptor bank: %zu descriptors, %zu bytes, %zu referenced files not in the archives\n",
                 records.descriptors.size(), bank.size(), missing);
    bool ok = run(o.sounds, sounds, Kind::Sound, "sounds.osk", &bank) &&
              run(o.music, music, Kind::Music, "music.osk", nullptr) &&
              run(o.voices, voices, Kind::Voice, "voices.osk", nullptr);
    std::fclose(log);
    if (failed) std::printf("%zu files failed, see %s/audio_report.txt\n", failed, o.out.c_str());
    return ok && !incomplete ? 0 : 1;
}
