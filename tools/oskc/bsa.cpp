#include "bsa.h"

#include "util.h"

#include <osk/hash.h>

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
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
    path_ = path_any_case(path);
    fd_ = ::open(path_.c_str(), O_RDONLY);  // read-only: never write into the game folder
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
        if (version_ != 103 && version_ != 104) throw ParseError("unsupported BSA version " + std::to_string(version_));
        u32 folder_off = h.u32_();
        flags_ = h.u32_();
        u32 folder_count = h.u32_();
        u32 file_count = h.u32_();
        u32 total_folder_name_len = h.u32_();
        u32 total_file_name_len = h.u32_();
        (void)total_folder_name_len;
        // Directory = folder records + (names + file records) + file name table. Read it in one go.
        u64 dir_end = folder_off + (u64)folder_count * 16 + total_folder_name_len + folder_count +
                      (u64)file_count * 16 + total_file_name_len;
        if (dir_end > file_size_) throw ParseError("directory past end of file");
        std::vector<u8> dir((size_t)dir_end);
        if (!read_at(0, dir.data(), dir.size())) throw ParseError("short directory");
        Reader r(dir.data(), dir.size());
        r.seek(folder_off);
        struct Folder { u32 count, offset; };
        std::vector<Folder> folders(folder_count);
        for (auto &f : folders) {
            r.u64_();  // hash (unused; we index by our own key)
            f.count = r.u32_();
            f.offset = r.u32_();
        }
        bool dir_names = (flags_ & BSA_F_DIR_NAMES) != 0;
        bool def_comp = (flags_ & BSA_F_COMPRESSED) != 0;
        std::vector<std::string> folder_of;  // per file
        files_.clear();
        files_.reserve(file_count);
        for (auto &f : folders) {
            // offset is relative to the file start + total_file_name_len (documented quirk)
            u64 at = (u64)f.offset - total_file_name_len;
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

bool BsaArchive::extract(const BsaFile &f, std::vector<u8> &out, std::string *err) const {
    auto fail = [&](const std::string &m) {
        if (err) *err = path_ + ":" + f.path + ": " + m;
        return false;
    };
    std::vector<u8> raw(f.size);
    if (!read_at(f.offset, raw.data(), raw.size())) return fail("read failed");
    size_t p = 0;
    if (version_ == 104 && (flags_ & BSA_F_EMBED_NAMES)) {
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
    if (orig / 1032 > raw.size() - p) return fail("impossible uncompressed size");  // deflate's best ratio
    out.resize(orig);
    uLongf dl = orig;
    int zr = ::uncompress(out.data(), &dl, raw.data() + p, (uLong)(raw.size() - p));
    if (zr != Z_OK || dl != orig) return fail("zlib error " + std::to_string(zr));
    return true;
}

bool BsaSet::add(const std::string &path, std::string *err) {
    auto a = std::make_unique<BsaArchive>();
    if (!a->open(path)) {
        if (err) *err = a->error();
        return false;
    }
    arcs_.push_back(std::move(a));
    return true;
}

void BsaSet::add_archive(std::unique_ptr<BsaArchive> a) { arcs_.push_back(std::move(a)); }

std::vector<std::string> language_archives(const std::string &data_dir, const std::string &name, const std::string &lang) {
    // suffixes in use: the string tables' language, and the codes of the other platforms' and later editions' archives
    static const struct { const char *lang; std::vector<const char *> codes; } kCodes[] = {
        {"english", {"en"}},        {"german", {"de", "ger"}},  {"french", {"fr", "fre"}},
        {"spanish", {"es", "spa"}}, {"italian", {"it", "ita"}}, {"polish", {"pl", "pol"}},
        {"russian", {"ru", "rus"}}, {"czech", {"cs", "cz"}},    {"japanese", {"ja", "jp"}},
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
    if (DIR *d = ::opendir(data_dir.c_str())) {
        while (const dirent *e = ::readdir(d)) {
            const std::string n = e->d_name, low = to_lower(n);
            if (low.size() > 4 && !low.compare(low.size() - 4, 4, ".bsa")) have[low.substr(0, low.size() - 4)] = data_dir + "/" + n;
        }
        ::closedir(d);
    }
    for (const std::string &w : want)
        if (auto it = have.find(w); it != have.end()) out.push_back(it->second);
    return out;
}

bool BsaSet::open_data_dir(const std::string &data_dir, const std::vector<std::string> &names, std::string *err,
                           const std::vector<std::string> &optional_names, const std::string &lang) {
    std::vector<std::string> localized;  // opened last: they override the neutral archives
    for (auto &n : names) {
        std::string p = data_dir + "/Skyrim - " + n + ".bsa";
        const std::vector<std::string> own = language_archives(data_dir, n, lang);
        localized.insert(localized.end(), own.begin(), own.end());
        if (!own.empty() && !file_exists(path_any_case(p))) continue;  // only under its language's name
        if (!add(p, err)) return false;
    }
    for (const auto &n : optional_names) {
        const std::vector<std::string> own = language_archives(data_dir, n, lang);
        localized.insert(localized.end(), own.begin(), own.end());
    }
    for (const auto &n : optional_names) {
        const std::string p = path_any_case(data_dir + "/Skyrim - " + n + ".bsa");
        struct stat st;
        if (::lstat(p.c_str(), &st) != 0 && errno == ENOENT) continue;
        if (!add(p, err)) return false;
    }
    for (const std::string &p : localized)
        if (!add(p, err)) return false;
    const std::string up = path_any_case(data_dir + "/Update.bsa");
    if (file_exists(up) && !add(up, err)) return false;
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
