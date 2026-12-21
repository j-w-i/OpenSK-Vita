#include "strings_table.h"
#include "text_encoding.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>

namespace osk {
namespace esm {

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool StringTables::add_table(const std::string &plugin_name, const u8 *data, size_t size, int kind) {
    if (size < 8) return false;
    u32 count, dsize;
    std::memcpy(&count, data, 4);
    std::memcpy(&dsize, data + 4, 4);
    size_t dir = 8 + (size_t)count * 8;
    if (dir > size || dir + dsize > size) return false;
    const u8 *blk = data + dir;
    auto &t = tables_[lower(plugin_name)];
    for (u32 i = 0; i < count; i++) {
        u32 id, off;
        std::memcpy(&id, data + 8 + i * 8, 4);
        std::memcpy(&off, data + 12 + i * 8, 4);
        if (off >= dsize) continue;
        if (kind == 0) {
            const char *s = (const char *)blk + off;
            t[id] = oska::to_utf8(std::string(s, strnlen(s, dsize - off)), lang_);
        } else {
            if (off + 4 > dsize) continue;
            u32 len;
            std::memcpy(&len, blk + off, 4);
            if (off + 4 + (size_t)len > dsize) continue;
            const char *s = (const char *)blk + off + 4;
            t[id] = oska::to_utf8(std::string(s, strnlen(s, len)), lang_);
        }
    }
    return true;
}

int StringTables::load_for_plugin(const std::string &dir, const std::string &plugin_name, const std::string &lang) {
    lang_ = lang;
    std::string stem = plugin_name;
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    static const char *ext[3] = {"STRINGS", "DLSTRINGS", "ILSTRINGS"};
    int n = 0;
    for (int k = 0; k < 3; k++) {
        std::string path = dir + "/" + stem + "_" + lang + "." + ext[k];
        FILE *f = std::fopen(path.c_str(), "rb");
        // Windows installations can use different filename casing on a case-sensitive host.
        if (!f) {
            DIR *d = opendir(dir.c_str());
            if (d) {
                const std::string wanted = lower(stem + "_" + lang + "." + ext[k]);
                while (dirent *entry = readdir(d)) {
                    if (lower(entry->d_name) == wanted) {
                        f = std::fopen((dir + "/" + entry->d_name).c_str(), "rb");
                        break;
                    }
                }
                closedir(d);
            }
        }
        if (!f) continue;
        std::fseek(f, 0, SEEK_END);
        long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::vector<u8> buf(sz > 0 ? (size_t)sz : 0);
        size_t got = buf.empty() ? 0 : std::fread(buf.data(), 1, buf.size(), f);
        std::fclose(f);
        if (got == buf.size() && add_table(plugin_name, buf.data(), buf.size(), k == 0 ? 0 : 1)) n++;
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

}  // namespace esm
}  // namespace osk
