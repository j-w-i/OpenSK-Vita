// Bethesda BSA v103/v104 reader (Oblivion/FO3/Skyrim LE). Read-only; thread-safe extraction (pread).
// Lookup by normalised data-relative path ("meshes/foo/bar.nif") via osk_path_key.
#pragma once

#include <osk/types.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace oska {

enum : u32 {
    BSA_F_DIR_NAMES = 0x1,
    BSA_F_FILE_NAMES = 0x2,
    BSA_F_COMPRESSED = 0x4,
    BSA_F_EMBED_NAMES = 0x100,  // v104: each file's data is prefixed by a bstring with its full path
};

struct BsaFile {
    std::string path;  // normalised: lowercase, '/'
    u64 offset = 0;    // absolute offset of the record data (incl. embedded name / original size)
    u32 size = 0;      // stored size (compression bit removed)
    bool compressed = false;
};

class BsaArchive {
public:
    ~BsaArchive();
    // Parses header + directory. Returns false and sets error() on failure.
    bool open(const std::string &path);
    // Parses an in-memory archive (tests).
    bool open_memory(std::vector<u8> bytes, const std::string &name = "<memory>");
    // The loose files under a Data folder that carry writing (carries_writing), as if they were an archive.
    void open_loose(const std::string &data_dir);
    // Forgets the files that carry no writing.
    void keep_writing();

    const std::string &path() const { return path_; }
    const std::string &error() const { return err_; }
    u32 version() const { return version_; }
    u32 flags() const { return flags_; }
    const std::vector<BsaFile> &files() const { return files_; }
    const BsaFile *find(const std::string &path) const;  // any spelling; normalised internally
    const BsaFile *find_key(u64 key) const;
    // Extracts (decompresses) a file. Thread-safe.
    bool extract(const BsaFile &f, std::vector<u8> &out, std::string *err = nullptr) const;

private:
    bool parse();
    bool read_at(u64 off, void *dst, size_t n) const;

    std::string path_, err_;
    int fd_ = -1;
    std::vector<u8> mem_;  // when opened from memory
    std::vector<std::string> disk_;  // loose files: where file `offset` lies
    u64 file_size_ = 0;
    u32 version_ = 0, flags_ = 0;
    std::vector<BsaFile> files_;
    std::unordered_map<u64, u32> index_;
};

// The archives of one language beside "Skyrim - <name>.bsa", in the order they are opened: "Skyrim - Voices_German.bsa",
// "Skyrim - Voices_de0.bsa" ... (any case). `lang` as in the string tables' names; empty = none. Skyrim (2011) keeps its
// translated voices in "Skyrim - Voices.bsa" itself; the other names come from installs with several languages.
std::vector<std::string> language_archives(const std::string &data_dir, const std::string &name, const std::string &lang);

// Signs, books, maps, graves and the dragons' letters, as a texture, picture or model ("textures/clutter/signage/roadsigns/..").
// Translations bring these as loose files or in an archive of their own.
bool carries_writing(const std::string &path);
// The archives the game's settings beside the Data folder name (Skyrim_default.ini, Skyrim.ini: sResourceArchiveList and List2)
// besides Bethesda's, in that order.
std::vector<std::string> settings_archives(const std::string &data_dir);

// Ordered set of archives; later archives override earlier ones (Update.bsa over Skyrim - *.bsa).
class BsaSet {
public:
    bool add(const std::string &path, std::string *err = nullptr);
    void add_archive(std::unique_ptr<BsaArchive> a);
    // Opens Skyrim - <names>.bsa then Update.bsa (if present) from a Data directory. With a language (given, or OSK_LANG in the
    // environment: convert_all.py sets it for every converter), that language's archives of the same names override them (and
    // may stand in for a missing one). Over all of them, as in the game: archives the settings name and loose files, but of
    // these only what carries writing (carries_writing). Other mods stay out: a body's texture without its model looks broken.
    bool open_data_dir(const std::string &data_dir, const std::vector<std::string> &names, std::string *err,
                       const std::vector<std::string> &optional_names = {}, const std::string &lang = {});
    const BsaFile *find(const std::string &path, const BsaArchive **owner = nullptr) const;
    bool extract(const std::string &path, std::vector<u8> &out, std::string *err = nullptr) const;
    // All visible (non-overridden) paths, sorted.
    std::vector<std::string> list(const std::string &prefix = std::string()) const;
    const std::vector<std::unique_ptr<BsaArchive>> &archives() const { return arcs_; }
    size_t overridden_count() const;

private:
    std::vector<std::unique_ptr<BsaArchive>> arcs_;
};

}  // namespace oska
