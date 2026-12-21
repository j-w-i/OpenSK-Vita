#include "strings_table.h"

#include "bsa.h"
#include "util.h"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace osk {
namespace esm {

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool StringTables::add_table(const std::string &plugin_name, const u8 *data, size_t size, int kind, text::Encoding enc) {
    if (size < 8) return false;
    u32 count, dsize;
    std::memcpy(&count, data, 4);
    std::memcpy(&dsize, data + 4, 4);
    size_t dir = 8 + (size_t)count * 8;
    if (dir > size || dir + dsize > size) return false;
    const u8 *blk = data + dir;
    std::vector<std::pair<u32, std::string>> raw;
    raw.reserve(count);
    text::Utf8Vote vote;
    for (u32 i = 0; i < count; i++) {
        u32 id, off;
        std::memcpy(&id, data + 8 + i * 8, 4);
        std::memcpy(&off, data + 12 + i * 8, 4);
        if (off >= dsize) continue;
        if (kind == 0) {
            const char *s = (const char *)blk + off;
            raw.emplace_back(id, std::string(s, strnlen(s, dsize - off)));
        } else {
            if (off + 4 > dsize) continue;
            u32 len;
            std::memcpy(&len, blk + off, 4);
            if (off + 4 + (size_t)len > dsize) continue;
            const char *s = (const char *)blk + off + 4;
            raw.emplace_back(id, std::string(s, strnlen(s, len)));
        }
        vote.add(raw.back().second);
    }
    auto &t = tables_[lower(plugin_name)];
    for (auto &kv : raw) t[kv.first] = text::to_utf8(kv.second, enc, vote.utf8());
    return true;
}

int StringTables::load_for_plugin(const std::string &dir, const std::string &plugin_name, const std::string &lang) {
    std::string stem = plugin_name;
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    static const char *ext[3] = {"STRINGS", "DLSTRINGS", "ILSTRINGS"};
    enc_ = text::encoding_of(lang);
    const size_t cut = dir.find_last_of("/\\");
    const std::string data_dir = cut == std::string::npos ? "." : dir.substr(0, cut), folder = cut == std::string::npos ? dir : dir.substr(cut + 1);
    auto read = [&](const std::string &name, std::vector<u8> &out) {
        const std::string loose = text::find_file(data_dir, folder + "/" + name);
        if (!loose.empty() && oska::read_file(loose, out)) return true;
        for (const std::string &a : {stem + ".bsa", std::string("Skyrim - Interface.bsa")}) {
            const std::string p = text::find_file(data_dir, a);
            oska::BsaArchive b;
            if (p.empty() || !b.open(p)) continue;
            if (const oska::BsaFile *f = b.find("strings/" + name))
                if (b.extract(*f, out)) return true;
        }
        return false;
    };
    int n = 0;
    for (int k = 0; k < 3; k++) {
        const std::string name = stem + "_" + lang + "." + ext[k];
        std::vector<u8> buf;
        if (read(name, buf)) {
            if (add_table(plugin_name, buf.data(), buf.size(), k == 0 ? 0 : 1, enc_)) n++;
            else std::fprintf(stderr, "warning: %s is damaged: verify the game's files in Steam\n", name.c_str());
        } else if (lower(lang) != "english" && read(stem + "_English." + ext[k], buf) &&
                   add_table(plugin_name, buf.data(), buf.size(), k == 0 ? 0 : 1)) {
            std::fprintf(stderr, "warning: no %s: its texts stay English\n", name.c_str());
        }
    }
    return n;
}

std::string StringTables::lookup(const std::string &plugin_name, u32 id) const {
    auto it = tables_.find(lower(plugin_name));
    if (it == tables_.end()) return {};
    auto j = it->second.find(id);
    return j == it->second.end() ? std::string() : j->second;
}

bool StringTables::find(const std::string &plugin_name, u32 id, std::string &out) const {
    auto it = tables_.find(lower(plugin_name));
    if (it == tables_.end()) return false;
    auto j = it->second.find(id);
    if (j == it->second.end()) return false;
    out = j->second;
    return true;
}

size_t StringTables::size() const {
    size_t n = 0;
    for (const auto &t : tables_) n += t.second.size();
    return n;
}

void StringTables::each(const std::function<void(const std::string &)> &f) const {
    for (const auto &t : tables_)
        for (const auto &kv : t.second) f(kv.second);
}

std::string StringTables::inline_text(const u8 *data, size_t size) const {
    const std::string raw((const char *)data, strnlen((const char *)data, size));
    return text::to_utf8(raw, enc_, text::is_utf8(raw) && enc_ != text::Encoding::Cp1250 && enc_ != text::Encoding::Cp1251);
}

}  // namespace esm
}  // namespace osk
