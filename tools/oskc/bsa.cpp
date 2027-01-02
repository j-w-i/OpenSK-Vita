#include "bsa.h"

#include "dds_se.h"
#include "lz4_frame.h"
#include "nif_se.h"
#include "plugin_list.h"
#include "util.h"

#include <osk/hash.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

namespace oska {

static std::string to_lower(std::string s) {
    for (char &c : s) c = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
    return s;
}

BsaArchive::~BsaArchive() {
    if (fd_ >= 0) ::close(fd_);
}

bool BsaArchive::open(const std::string &path) {
    path_ = path;
    fd_ = ::open(path.c_str(), O_RDONLY);  // read-only: never write into the game folder
    if (fd_ < 0) { err_ = "cannot open " + path; return false; }
    struct stat st;
    if (::fstat(fd_, &st) != 0) { err_ = "stat failed"; return false; }
    file_size_ = (u64)st.st_size;
    return parse();
}

bool BsaArchive::open_memory(std::vector<u8> bytes, const std::string &name) {
    path_ = name;
    mem_ = std::move(bytes);
    file_size_ = mem_.size();
    return parse();
}

bool carries_writing(const std::string &path) {
    const std::string p = norm_path(path);
    const bool texture = starts_with(p, "textures/"), model = starts_with(p, "meshes/");
    const std::string ext = p.size() > 4 ? p.substr(p.size() - 4) : std::string();
    if (!(texture && (ext == ".dds" || ext == ".png")) && !(model && ext == ".nif")) return false;
    if (starts_with(p, "textures/interface/")) return true; // pictures in books, treasure maps
    if (starts_with(p, "textures/actors/") || starts_with(p, "meshes/actors/") || starts_with(p, "textures/effects/")) return false;
    for (const char *w : {"clutter/signage/", "clutter/books/", "bookflats", "gravestone", "tombstone", "dragonrunealphabet", "wordwall", "dragonmap/",
                          "civilwarmap", "reachmenmap", "tgmap", "tgshippingmap", "battlemap", "observatoryskyrimmap"})
        if (p.find(w) != std::string::npos) return true;
    for (size_t at = p.find("sign"); at != std::string::npos; at = p.find("sign", at + 1)) // mrksigngengoods, dockcolstrsign; no "design"
        if (at < 2 || p.compare(at - 2, 2, "de")) return true;
    return false;
}

// What the converters read: Skyrim's (2011) own kinds. Files made for the Special Edition have the same names; its own folder
// may hold either (extract() turns them into the first).
static bool loose_ok(const std::string &file, const std::string &rel, bool se) {
    u8 h[128] = {};
    FILE *f = std::fopen(file.c_str(), "rb");
    if (!f) return false;
    const size_t n = std::fread(h, 1, sizeof h, f);
    std::fclose(f);
    const std::string ext = rel.substr(rel.size() - 4);
    if (ext == ".dds") return n == 128 && !std::memcmp(h, "DDS ", 4) && (se || std::memcmp(h + 84, "DX10", 4));
    if (ext == ".png") return n > 8 && !std::memcmp(h, "\x89PNG", 4);
    static const char kNif[] = "Gamebryo File Format, Version 20.2.0.7\n"; // then version, endian, user version, blocks, user version 2
    if (n < 128 || std::memcmp(h, kNif, sizeof kNif - 1)) return false;
    const u8 *q = h + sizeof kNif - 1;
    return q[5] == 12 && (q[13] == 83 || (se && q[13] == 100));
}

void BsaArchive::open_loose(const std::string &data_dir) {
    path_ = data_dir + " (loose files)";
    const bool se = special_edition(data_dir);
    version_ = 104;
    auto walk = [&](auto &&self, const std::string &dir, const std::string &rel, int deep) -> void {
        for (const std::string &n : list_dir(dir)) {
            const std::string at = dir + "/" + n, r = rel.empty() ? to_lower(n) : rel + "/" + to_lower(n);
            struct stat st;
            if (n[0] == '.' || ::stat(at.c_str(), &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                if (deep < 12 && (deep || r == "textures" || r == "meshes")) self(self, at, r, deep + 1);
            } else if (carries_writing(r)) {
                if (!loose_ok(at, r, se)) {
                    std::fprintf(stderr, "warning: %s is not of Skyrim's (2011) kind: the archives' own is used\n", at.c_str());
                    continue;
                }
                BsaFile f;
                f.path = norm_path(r), f.offset = disk_.size(), f.size = (u32)st.st_size;
                index_[osk_path_key(f.path.c_str())] = (u32)files_.size();
                files_.push_back(f), disk_.push_back(at);
            }
        }
    };
    walk(walk, data_dir, "", 0);
}

void BsaArchive::keep_writing() {
    files_.erase(std::remove_if(files_.begin(), files_.end(), [](const BsaFile &f) { return !carries_writing(f.path); }), files_.end());
    index_.clear();
    for (u32 i = 0; i < files_.size(); i++) index_[osk_path_key(files_[i].path.c_str())] = i;
}

bool BsaArchive::read_at(u64 off, void *dst, size_t n) const {
    if (off > file_size_ || n > file_size_ - off) return false;
    if (fd_ < 0) {
        std::memcpy(dst, mem_.data() + off, n);
        return true;
    }
    size_t done = 0;
    while (done < n) {
        ssize_t r = ::pread(fd_, (u8 *)dst + done, n - done, (off_t)(off + done));
        if (r <= 0) return false;
        done += (size_t)r;
    }
    return true;
}

bool BsaArchive::parse() {
    try {
        u8 hb[36];
        if (!read_at(0, hb, sizeof hb)) throw ParseError("short header");
        Reader h(hb, sizeof hb);
        if (h.u32_() != OSK_FOURCC('B', 'S', 'A', 0)) throw ParseError("bad magic");
        version_ = h.u32_();
        if (version_ != 103 && version_ != 104 && version_ != 105) throw ParseError("unsupported BSA version " + std::to_string(version_));
        u32 folder_off = h.u32_();
        flags_ = h.u32_();
        u32 folder_count = h.u32_();
        u32 file_count = h.u32_();
        u32 total_folder_name_len = h.u32_();
        u32 total_file_name_len = h.u32_();
        (void)total_folder_name_len;
        // Directory = folder records + (names + file records) + file name table. Read it in one go.
        u64 dir_end = folder_off + (u64)folder_count * (version_ == 105 ? 24 : 16) + total_folder_name_len + folder_count +
                      (u64)file_count * 16 + total_file_name_len;
        if (dir_end > file_size_) throw ParseError("directory past end of file");
        std::vector<u8> dir((size_t)dir_end);
        if (!read_at(0, dir.data(), dir.size())) throw ParseError("short directory");
        Reader r(dir.data(), dir.size());
        r.seek(folder_off);
        struct Folder { u32 count; u64 offset; };
        std::vector<Folder> folders(folder_count);
        for (auto &f : folders) {
            r.u64_();  // hash (unused; we index by our own key)
            f.count = r.u32_();
            if (version_ == 105) r.u32_(), f.offset = r.u64_();
            else f.offset = r.u32_();
        }
        bool dir_names = (flags_ & BSA_F_DIR_NAMES) != 0;
        bool def_comp = (flags_ & BSA_F_COMPRESSED) != 0;
        std::vector<std::string> folder_of;  // per file
        files_.clear();
        files_.reserve(file_count);
        for (auto &f : folders) {
            // offset is relative to the file start + total_file_name_len (documented quirk)
            u64 at = f.offset - total_file_name_len;
            r.seek((size_t)at);
            std::string fname;
            if (dir_names) {
                u8 len = r.u8_();
                fname = r.str(len);
            }
            for (u32 i = 0; i < f.count; i++) {
                BsaFile bf;
                r.u64_();  // hash
                u32 sz = r.u32_();
                bf.offset = r.u32_();
                bf.compressed = def_comp != ((sz & 0x40000000u) != 0);
                bf.size = sz & 0x3FFFFFFFu;
                files_.push_back(bf);
                folder_of.push_back(fname);
            }
        }
        if (files_.size() != file_count) throw ParseError("file count mismatch");
        if (flags_ & BSA_F_FILE_NAMES) {
            // name table follows the last folder's file records
            size_t at = dir.size() - total_file_name_len;
            r.seek(at);
            for (size_t i = 0; i < files_.size(); i++) {
                std::string n;
                for (;;) {
                    char c = (char)r.u8_();
                    if (!c) break;
                    n.push_back(c);
                }
                files_[i].path = norm_path(folder_of[i].empty() ? n : folder_of[i] + "/" + n);
            }
        }
        index_.clear();
        // Creation Club's things in the Special Edition's archives stay out, as its records do (esm_se.cpp)
        if (version_ == 105)
            files_.erase(std::remove_if(files_.begin(), files_.end(), [](const BsaFile &f) {
                return f.path.find("/creationclub/") != std::string::npos || f.path.find("/bgssse") != std::string::npos; }), files_.end());
        for (u32 i = 0; i < files_.size(); i++) index_[osk_path_key(files_[i].path.c_str())] = i;
    } catch (const std::exception &e) {
        err_ = path_ + ": " + e.what();
        return false;
    }
    return true;
}

const BsaFile *BsaArchive::find_key(u64 key) const {
    auto it = index_.find(key);
    return it == index_.end() ? nullptr : &files_[it->second];
}

const BsaFile *BsaArchive::find(const std::string &path) const { return find_key(osk_path_key(norm_path(path).c_str())); }

bool BsaArchive::extract(const BsaFile &f, std::vector<u8> &out, std::string *err, bool as_stored) const {
    // The Special Edition's rock faces come once more with a map for its snow shader in the alpha: the plain picture serves.
    static const std::string kLand = "textures/landscape/", kMask = "01mask.dds", kMask2 = "02mask.dds";
    const auto ends = [&](const std::string &e) { return f.path.size() > e.size() && !f.path.compare(f.path.size() - e.size(), e.size(), e); };
    if (version_ == 105 && !as_stored && !f.path.compare(0, kLand.size(), kLand) && (ends(kMask) || ends(kMask2)))
        if (const BsaFile *plain = find_key(osk_path_key((f.path.substr(0, f.path.size() - 8) + ".dds").c_str()))) return extract(*plain, out, err);
    if (!unpack(f, out, err)) return false;
    if (as_stored) return true;
    std::string why;
    if (nif_is_se(out.data(), out.size()) ? nif_from_se(out, out, why) : !dds_is_se(out.data(), out.size(), version_ == 105) || dds_from_se(f.path, out, out, why)) return true;
    if (err) *err = path_ + ":" + f.path + ": " + why;
    return false;
}

bool BsaArchive::unpack(const BsaFile &f, std::vector<u8> &out, std::string *err) const {
    auto fail = [&](const std::string &m) {
        if (err) *err = path_ + ":" + f.path + ": " + m;
        return false;
    };
    if (!disk_.empty()) return read_file(disk_[(size_t)f.offset], out) || fail("read failed");
    std::vector<u8> raw(f.size);
    if (!read_at(f.offset, raw.data(), raw.size())) return fail("read failed");
    size_t p = 0;
    if (version_ >= 104 && (flags_ & BSA_F_EMBED_NAMES)) {
        if (raw.empty()) return fail("empty record");
        // "data\folder\file.ext" before the data. Archives from some packers set the flag without writing the names:
        // only what names this file is taken off.
        const size_t n = raw[0], slash = f.path.rfind('/');
        const std::string file = slash == std::string::npos ? f.path : f.path.substr(slash + 1);
        const std::string name = n < raw.size() ? norm_path(std::string((const char *)raw.data() + 1, n)) : std::string();
        auto ends = [&](const std::string &s) {
            return s.size() >= file.size() && !s.compare(s.size() - file.size(), file.size(), file);
        };
        if (!file.empty() ? ends(name.substr(0, name.find('\0'))) : n < raw.size()) p = 1 + n;
    }
    if (p > raw.size()) return fail("bad embedded name");
    if (!f.compressed) {
        out.assign(raw.begin() + (long)p, raw.end());
        return true;
    }
    if (raw.size() < p + 4) return fail("short compressed record");
    u32 orig;
    std::memcpy(&orig, raw.data() + p, 4);
    p += 4;
    if (version_ == 105) {
        std::string why;
        return lz4_frame(raw.data() + p, raw.size() - p, orig, out, &why) || fail(why);
    }
    if (orig / 1032 > raw.size() - p) return fail("impossible uncompressed size");  // deflate's best ratio
    out.resize(orig);
    uLongf dl = orig;
    int zr = ::uncompress(out.data(), &dl, raw.data() + p, (uLong)(raw.size() - p));
    if (zr != Z_OK || dl != orig) return fail("zlib error " + std::to_string(zr));
    return true;
}

bool BsaSet::add(const std::string &path, std::string *err) {
    for (const std::string &p : archive_files(path)) {
        auto a = std::make_unique<BsaArchive>();
        if (!a->open(p)) {
            if (err) *err = a->error();
            return false;
        }
        arcs_.push_back(std::move(a));
    }
    return true;
}

bool special_edition(const std::string &data_dir) {
    return file_exists(data_dir + "/Skyrim - Meshes0.bsa") && !file_exists(data_dir + "/Skyrim - Meshes.bsa");
}

std::vector<std::string> archive_files(const std::string &path) {
    std::vector<std::string> out;
    const size_t cut = path.find_last_of("/\\");
    const std::string dir = cut == std::string::npos ? "." : path.substr(0, cut), name = path.substr(cut == std::string::npos ? 0 : cut + 1);
    if (file_exists(path) || !special_edition(dir)) return {path};
    if (to_lower(name) == "update.bsa") {
        if (file_exists(dir + "/Skyrim - Patch.bsa")) out.push_back(dir + "/Skyrim - Patch.bsa");
        return out;
    }
    const std::string stem = path.substr(0, path.rfind('.'));
    for (int i = 0; file_exists(stem + std::to_string(i) + ".bsa"); i++) out.push_back(stem + std::to_string(i) + ".bsa");
    if (out.empty() && to_lower(name) == "skyrim - voices.bsa") {
        // Only under a language's name, and every language's texts are there: whoever chose another one hears these.
        for (const std::string &n : list_dir(dir)) {
            const std::string l = to_lower(n);
            if (starts_with(l, "skyrim - voices_") && ends_with(l, "0.bsa")) out.insert(l == "skyrim - voices_en0.bsa" ? out.begin() : out.end(), dir + "/" + n);
        }
        if (out.size() > 1) out.resize(1);
    }
    return out.empty() ? std::vector<std::string>{path} : out;  // (opening it says that it is missing)
}

std::vector<std::string> all_archives(const std::string &data_dir) {
    std::vector<std::string> out;
    const bool se = special_edition(data_dir);
    for (const std::string &n : list_dir(data_dir)) {
        const std::string l = to_lower(n);
        if (l.size() > 4 && !l.compare(l.size() - 4, 4, ".bsa") && (!se || !l.compare(0, 9, "skyrim - "))) out.push_back(n);
    }
    return out;
}

void BsaSet::add_archive(std::unique_ptr<BsaArchive> a) { arcs_.push_back(std::move(a)); }

std::vector<std::string> language_archives(const std::string &data_dir, const std::string &name, const std::string &lang) {
    // suffixes in use: the string tables' language, and the codes of the other platforms' and later editions' archives
    static const struct { const char *lang; std::vector<const char *> codes; } kCodes[] = {
        {"english", {"en"}},        {"german", {"de", "ger"}},  {"french", {"fr", "fre"}},
        {"spanish", {"es", "spa"}}, {"italian", {"it", "ita"}}, {"polish", {"pl", "pol"}},
        {"russian", {"ru", "rus"}}, {"czech", {"cs", "cz"}},    {"japanese", {"ja", "jp"}},
        {"chinese", {"zh", "cn", "ch", "tc", "zhhant"}},
    };
    std::vector<std::string> out;
    const std::string l = to_lower(lang);
    if (l.empty()) return out;
    std::vector<std::string> want;  // in the order they are opened
    auto add_tag = [&](const std::string &t) {
        for (const char *sep : {"_", " - ", " "}) want.push_back(to_lower("skyrim - " + name) + sep + t);
    };
    for (const auto &k : kCodes)
        if (l == k.lang)
            for (const char *c : k.codes) {
                for (const char *n : {"", "0", "1", "2"}) add_tag(std::string(c) + n);
            }
    add_tag(l);
    std::map<std::string, std::string> have;
    for (const std::string &n : list_dir(data_dir)) {
        const std::string low = to_lower(n);
        if (low.size() > 4 && !low.compare(low.size() - 4, 4, ".bsa")) have[low.substr(0, low.size() - 4)] = data_dir + "/" + n;
    }
    for (const std::string &w : want)
        if (auto it = have.find(w); it != have.end()) out.push_back(it->second);
    return out;
}

std::vector<std::string> settings_archives(const std::string &data_dir) {
    static const std::set<std::string> kOwn = {"skyrim - animations.bsa", "skyrim - interface.bsa", "skyrim - meshes.bsa", "skyrim - misc.bsa", "skyrim - shaders.bsa",
                                               "skyrim - sounds.bsa", "skyrim - textures.bsa", "skyrim - voices.bsa", "skyrim - voicesextra.bsa", "update.bsa",
                                               "dawnguard.bsa", "hearthfires.bsa", "dragonborn.bsa"};
    std::map<std::string, std::string> have;
    for (const std::string &n : list_dir(data_dir)) have[to_lower(n)] = data_dir + "/" + n;
    std::vector<std::string> out;
    const bool se = special_edition(data_dir);
    auto own = [&](const std::string &n) { // of the Special Edition also the add-ons that come with it
        return kOwn.count(n) || (se && (!n.compare(0, 9, "skyrim - ") || !n.compare(0, 2, "cc") || n == "_resourcepack.bsa" || n == "marketplacetextures.bsa"));
    };
    for (const char *ini : {"/../Skyrim_default.ini", "/../Skyrim.ini", "/Skyrim.ini"}) {
        std::vector<u8> d;
        if (!read_file(data_dir + ini, d)) continue;
        const std::string text = to_lower(std::string(d.begin(), d.end()));
        for (const char *key : {"sresourcearchivelist", "sresourcearchivelist2"}) {
            for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + 1)) {
                if (at && text[at - 1] != '\n' && text[at - 1] != '\r') continue; // a comment
                size_t q = at + std::strlen(key);
                while (q < text.size() && (text[q] == ' ' || text[q] == '\t')) q++;
                if (q >= text.size() || text[q] != '=') continue;
                const size_t end = std::min(text.find_first_of("\r\n", q), text.size());
                for (q++; q < end;) {
                    size_t c = std::min(text.find(',', q), end), a = q, b = c;
                    q = c + 1;
                    while (a < b && (text[a] == ' ' || text[a] == '\t')) a++;
                    while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t')) b--;
                    const std::string name = text.substr(a, b - a);
                    auto it = have.find(name);
                    if (it == have.end() || own(name)) continue;
                    if (std::find(out.begin(), out.end(), it->second) == out.end()) out.push_back(it->second);
                }
            }
        }
    }
    return out;
}

bool BsaSet::open_data_dir(const std::string &data_dir, const std::vector<std::string> &names, std::string *err,
                           const std::vector<std::string> &optional_names, const std::string &language) {
    const char *env = std::getenv("OSK_LANG");
    const std::string lang = !language.empty() || !env ? language : std::string(env);
    std::vector<std::string> localized;  // opened last: they override the neutral archives
    for (auto &n : names) {
        std::string p = data_dir + "/Skyrim - " + n + ".bsa";
        const std::vector<std::string> own = language_archives(data_dir, n, lang);
        localized.insert(localized.end(), own.begin(), own.end());
        if (!own.empty() && !file_exists(p)) continue;  // only under its language's name
        if (!add(p, err)) return false;
    }
    for (const auto &n : optional_names) {
        const std::vector<std::string> own = language_archives(data_dir, n, lang);
        localized.insert(localized.end(), own.begin(), own.end());
    }
    for (const auto &n : optional_names) {
        std::string p = data_dir + "/Skyrim - " + n + ".bsa";
        struct stat st;
        if (::lstat(p.c_str(), &st) != 0 && errno == ENOENT) continue;
        if (!add(p, err)) return false;
    }
    for (const std::string &p : localized)
        if (!add(p, err)) return false;
    std::string up = data_dir + "/Update.bsa";
    if ((file_exists(up) || special_edition(data_dir)) && !add(up, err)) return false;
    for (const std::string &p : plugin_archives(data_dir))
        if (!add(p, err)) return false;
    if (std::none_of(names.begin(), names.end(), [](const std::string &n) { return n == "Textures" || n == "Meshes"; })) return true;
    for (const std::string &p : settings_archives(data_dir)) {
        auto a = std::make_unique<BsaArchive>();
        if (!a->open(p)) { std::fprintf(stderr, "warning: %s\n", a->error().c_str()); continue; }
        a->keep_writing();
        if (!a->files().empty()) arcs_.push_back(std::move(a));
    }
    auto loose = std::make_unique<BsaArchive>();
    loose->open_loose(data_dir);
    if (!loose->files().empty()) arcs_.push_back(std::move(loose));
    return true;
}

std::vector<std::string> plugin_archives(const std::string &data_dir) {
    std::vector<std::string> out;
    const char *env = std::getenv("OSKC_PLUGINS");
    if (!env || !*env) return out;
    const bool se = special_edition(data_dir);  // it has no archives of their own for the DLCs, only for what came after them (Survival Mode)
    std::map<std::string, std::string> have;
    for (const std::string &n : list_dir(data_dir)) have[to_lower(n)] = data_dir + "/" + n;
    for (const std::string &p : osk::esm::default_plugins(data_dir)) {
        const std::string l = to_lower(p);
        if (l == "skyrim.esm" || l == "update.esm" || (se && (l == "dawnguard.esm" || l == "hearthfires.esm" || l == "dragonborn.esm"))) continue;
        if (auto it = have.find(l.substr(0, l.rfind('.')) + ".bsa"); it != have.end()) out.push_back(it->second);
    }
    return out;
}

bool BsaSet::open_with_plugins(const std::string &path, std::string *err) {
    if (!add(path, err)) return false;
    const size_t cut = path.find_last_of("/\\");
    for (const std::string &p : plugin_archives(cut == std::string::npos ? "." : path.substr(0, cut)))
        if (!add(p, err)) return false;
    return true;
}

const BsaFile *BsaSet::find(const std::string &path, const BsaArchive **owner) const {
    u64 k = osk_path_key(norm_path(path).c_str());
    for (size_t i = arcs_.size(); i-- > 0;) {
        if (const BsaFile *f = arcs_[i]->find_key(k)) {
            if (owner) *owner = arcs_[i].get();
            return f;
        }
    }
    return nullptr;
}

bool BsaSet::extract(const std::string &path, std::vector<u8> &out, std::string *err) const {
    const BsaArchive *a = nullptr;
    const BsaFile *f = find(path, &a);
    if (!f) {
        if (err) *err = "not found in archives: " + path;
        return false;
    }
    return a->extract(*f, out, err);
}

std::vector<std::string> BsaSet::list(const std::string &prefix) const {
    std::set<std::string> s;
    std::string pf = norm_path(prefix);
    for (auto &a : arcs_)
        for (auto &f : a->files())
            if (pf.empty() || starts_with(f.path, pf)) s.insert(f.path);
    return std::vector<std::string>(s.begin(), s.end());
}

size_t BsaSet::overridden_count() const {
    size_t n = 0;
    for (size_t i = 0; i < arcs_.size(); i++)
        for (auto &f : arcs_[i]->files()) {
            u64 k = osk_path_key(f.path.c_str());
            for (size_t j = i + 1; j < arcs_.size(); j++)
                if (arcs_[j]->find_key(k)) { n++; break; }
        }
    return n;
}

}  // namespace oska
