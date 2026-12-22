// osk-soundscape: Skyrim MUSC/MUST/REGN/WTHR/CELL/REFR/FSTS records -> soundscape.osk (OSSC table). Owner: H2.
//   osk-soundscape --data "<Skyrim>/Data" [--out ~/OpenSK-Vita-data] [--music music.osk]
#include "plugin_list.h"
#include "common/pak_writer.h"
#include "soundscape_convert.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unordered_set>

static bool read_pak_keys(const std::string &path, std::unordered_set<u64> &keys) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    OskPakHeader h{};
    bool ok = std::fread(&h, sizeof h, 1, f) == 1 && h.magic == OSK_PAK_MAGIC;
    if (ok) {
        std::vector<OskPakEntry> e(h.entry_count);
        ok = fseeko(f, (off_t)h.toc_offset, SEEK_SET) == 0 &&
             std::fread(e.data(), sizeof(OskPakEntry), e.size(), f) == e.size();
        for (auto &x : e) keys.insert(x.key);
    }
    std::fclose(f);
    return ok;
}

int main(int argc, char **argv) {
    std::string data, out, music;
    const char *home = std::getenv("HOME");
    out = std::string(home ? home : ".") + "/OpenSK-Vita-data";
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--music" && i + 1 < argc) music = argv[++i];
        else { std::fprintf(stderr, "usage: osk-soundscape --data <Skyrim/Data> [--out dir] [--music music.osk]\n"); return 2; }
    }
    if (data.empty()) { std::fprintf(stderr, "--data required\n"); return 2; }
    if (music.empty()) music = out + "/music.osk";
    auto t0 = std::chrono::steady_clock::now();

    osk::esm::LoadOrder lo;
    std::string err;
    for (const std::string &pl : osk::esm::default_plugins(data))  // OSKC_PLUGINS (DLC / mods) or Skyrim + Update
        if (!lo.add_file(data + "/" + pl, &err)) { std::fprintf(stderr, "%s: %s\n", pl.c_str(), err.c_str()); return 1; }
    if (!lo.build(&err)) { std::fprintf(stderr, "load order: %s\n", err.c_str()); return 1; }

    std::unordered_set<u64> music_keys;
    ossc::Options opt;
    if (read_pak_keys(music, music_keys)) opt.music_exists = [&](u64 k) { return music_keys.count(k) != 0; };
    else std::fprintf(stderr, "warning: %s not readable, track existence not checked\n", music.c_str());

    ossc::Report rep;
    std::vector<u8> blob = ossc::build(lo, opt, &rep);

    const std::string final_path = out + "/soundscape.osk", tmp = final_path + ".tmp";
    osk::PakWriter w;
    if (!w.open(tmp) || !w.add(OSK_SSC_KEY, OSK_ASSET_RECORDS, blob.data(), blob.size(), "soundscape") || !w.finish()) {
        std::fprintf(stderr, "write %s failed\n", tmp.c_str());
        return 1;
    }
    if (std::rename(tmp.c_str(), final_path.c_str()) != 0) { std::perror("rename"); return 1; }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    char sum[1024];
    std::snprintf(sum, sizeof sum,
                  "soundscape.osk: %zu bytes in %.2f s (HOST)\n"
                  "music types %u, tracks %u (missing in music.osk %u, with non-time conditions %u)\n"
                  "regions with sound data %u, region sounds %u, weather sounds %u\n"
                  "cells %u (with music %u, of which from the location %u, from the world %u) in %u worlds (with music %u), emitters %u (SOUN %u, ACTI %u, MSTT %u, LIGH %u)\n"
                  "footstep rows %u (materials falling back to default %u)\n",
                  blob.size(), secs, rep.music_types, rep.tracks, rep.tracks_missing, rep.tracks_unknown_cond,
                  rep.regions, rep.region_sounds, rep.weather_sounds, rep.cells, rep.cells_with_music, rep.cells_music_location, rep.cells_music_world, rep.worlds, rep.worlds_with_music, rep.emitters,
                  rep.emitters_by_type[0], rep.emitters_by_type[1], rep.emitters_by_type[2], rep.emitters_by_type[3],
                  rep.footsteps, rep.footstep_materials_default);
    std::fputs(sum, stdout);
    std::string report_path = out + "/soundscape_report.txt";
    if (FILE *f = std::fopen(report_path.c_str(), "w")) {
        std::fputs(sum, f);
        std::fputs(rep.text.c_str(), f);
        std::fclose(f);
    }
    return 0;
}
