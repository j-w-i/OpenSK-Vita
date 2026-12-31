// osk-bsa: debug tool for BSA archives.
//   osk-bsa info    <a.bsa> [b.bsa ...]
//   osk-bsa list    [--prefix p] <a.bsa> [b.bsa ...]        (later archives override earlier ones)
//   osk-bsa extract <path-in-archive> <out-file> <a.bsa> [b.bsa ...]
//   osk-bsa extract-prefix <prefix> <out-dir> <a.bsa> [b.bsa ...]
//   osk-bsa writing <Skyrim/Data> [language]                (signs, books and maps of the player's own: what overrides Bethesda's)
#include "bsa.h"
#include "util.h"

#include <osk/hash.h>

#include <cstdio>
#include <cstring>

using namespace oska;

static int usage() {
    std::fprintf(stderr,
                 "usage: osk-bsa info <bsa>...\n"
                 "       osk-bsa list [--prefix p] <bsa>...\n"
                 "       osk-bsa extract <path> <out-file> <bsa>...\n"
                 "       osk-bsa extract-prefix <prefix> <out-dir> <bsa>...\n"
                 "       osk-bsa writing <Skyrim/Data> [language]\n");
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 3) return usage();
    std::string cmd = argv[1];
    int i = 2;
    std::string prefix, a1, a2;
    if (cmd == "list" && i + 1 < argc && !std::strcmp(argv[i], "--prefix")) { prefix = argv[i + 1]; i += 2; }
    if (cmd == "extract" || cmd == "extract-prefix") {
        if (argc < 5) return usage();
        a1 = argv[i++];
        a2 = argv[i++];
    }
    if (cmd == "writing") {
        BsaSet set;
        std::string err;
        if (!set.open_data_dir(argv[2], {"Textures", "Meshes"}, &err, {}, argc > 3 ? argv[3] : "")) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        for (auto &p : set.list()) {
            if (!carries_writing(p)) continue;
            const BsaArchive *a = nullptr;
            const BsaFile *f = set.find(p, &a);
            std::vector<u8> d;
            if (!a->extract(*f, d, &err)) std::fprintf(stderr, "warning: %s\n", err.c_str());
            const std::string at = a->path(), n = norm_path(at.substr(at.find_last_of("/\\") + 1));
            if (n != "skyrim - textures.bsa" && n != "skyrim - meshes.bsa" && n != "update.bsa") std::printf("%016llx %s %s\n", (unsigned long long)osk_fnv1a64(d.data(), d.size(), 0xCBF29CE484222325ull), p.c_str(), at.c_str());
        }
        return 0;
    }
    BsaSet set;
    for (; i < argc; i++) {
        std::string err;
        if (!set.add(argv[i], &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    }
    if (cmd == "info") {
        for (auto &a : set.archives()) {
            size_t comp = 0;
            u64 bytes = 0;
            for (auto &f : a->files()) { comp += f.compressed; bytes += f.size; }
            std::printf("%s: v%u flags=0x%x files=%zu compressed=%zu stored=%.1f MB\n", a->path().c_str(), a->version(),
                        a->flags(), a->files().size(), comp, bytes / 1048576.0);
        }
        std::printf("overridden entries: %zu\n", set.overridden_count());
        return 0;
    }
    if (cmd == "list") {
        for (auto &p : set.list(prefix)) {
            const BsaArchive *a = nullptr;
            const BsaFile *f = set.find(p, &a);
            std::printf("%10u %c %s\n", f->size, f->compressed ? 'z' : '-', p.c_str());
        }
        return 0;
    }
    if (cmd == "extract") {
        std::vector<u8> d;
        std::string err;
        if (!set.extract(a1, d, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        if (!write_file(a2, d.data(), d.size())) { std::fprintf(stderr, "error: cannot write %s\n", a2.c_str()); return 1; }
        std::printf("%s: %zu bytes\n", a2.c_str(), d.size());
        return 0;
    }
    if (cmd == "extract-prefix") {
        size_t n = 0;
        for (auto &p : set.list(a1)) {
            std::vector<u8> d;
            std::string err;
            if (!set.extract(p, d, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); continue; }
            std::string out = a2 + "/" + p;
            make_dirs(out.substr(0, out.find_last_of('/')));
            if (write_file(out, d.data(), d.size())) n++;
        }
        std::printf("extracted %zu files\n", n);
        return 0;
    }
    return usage();
}
