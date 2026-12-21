#include "util.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <thread>

namespace oska {

bool read_file(const std::string &path, std::vector<u8> &out) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    bool ok = n <= 0 || std::fread(out.data(), 1, (size_t)n, f) == (size_t)n;
    std::fclose(f);
    return ok;
}

bool write_file(const std::string &path, const void *data, size_t size) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = !size || std::fwrite(data, 1, size, f) == size;
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}

bool write_text(const std::string &path, const std::string &s) { return write_file(path, s.data(), s.size()); }

std::vector<std::string> read_lines(const std::string &path) {
    std::vector<std::string> out;
    std::vector<u8> d;
    if (!read_file(path, d)) return out;
    std::string cur;
    auto flush = [&] {
        size_t a = cur.find_first_not_of(" \t\r");
        size_t b = cur.find_last_not_of(" \t\r");
        if (a != std::string::npos) {
            std::string t = cur.substr(a, b - a + 1);
            if (t[0] != '#') out.push_back(t);
        }
        cur.clear();
    };
    for (u8 c : d) {
        if (c == '\n') flush();
        else cur.push_back((char)c);
    }
    flush();
    return out;
}

bool file_exists(const std::string &path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

std::string path_any_case(const std::string &path) {
    if (file_exists(path)) return path;
    const size_t cut = path.find_last_of("/\\");
    const std::string dir = cut == std::string::npos ? "." : path.substr(0, cut), name = path.substr(cut == std::string::npos ? 0 : cut + 1);
    std::string hit;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (const dirent *e = ::readdir(d))
            if (!strcasecmp(e->d_name, name.c_str())) {
                hit = dir + "/" + e->d_name;
                break;
            }
        ::closedir(d);
    }
    return hit.empty() ? path : hit;
}

void make_dirs(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur.push_back(path[i]);
        if (path[i] == '/' && i) ::mkdir(cur.c_str(), 0755);
    }
    ::mkdir(path.c_str(), 0755);
}

bool starts_with(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string &s, const std::string &x) {
    return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}

std::string norm_path(const std::string &p) {
    std::string s;
    s.reserve(p.size());
    for (char c : p) {
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c == '\\') c = '/';
        s.push_back(c);
    }
    if (starts_with(s, "data/")) s.erase(0, 5);
    size_t k = 0;
    while (k < s.size() && s[k] == '/') k++;
    s.erase(0, k);
    // collapse duplicate slashes (seen in some texture sets: "textures\\\\foo")
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        if (c == '/' && !o.empty() && o.back() == '/') continue;
        o.push_back(c);
    }
    return o;
}

std::string norm_texture_path(const std::string &p) {
    std::string s = norm_path(p);
    // trim whitespace
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t k = s.find_first_not_of(" \t");
    if (k == std::string::npos) return std::string();
    s.erase(0, k);
    if (s.empty()) return s;
    if (!starts_with(s, "textures/")) s = "textures/" + s;
    return s;
}

u16 f32_to_f16(float f) {
    u32 x;
    std::memcpy(&x, &f, 4);
    u32 sign = (x >> 16) & 0x8000u;
    u32 exp = (x >> 23) & 0xFFu;
    u32 man = x & 0x7FFFFFu;
    if (exp == 0xFF) return (u16)(sign | 0x7C00u | (man ? 0x200u : 0));  // inf / nan
    int e = (int)exp - 127 + 15;
    if (e >= 31) return (u16)(sign | 0x7C00u);                          // overflow -> inf
    if (e <= 0) {                                                        // denormal / zero
        if (e < -10) return (u16)sign;
        man |= 0x800000u;
        u32 shift = (u32)(14 - e);
        u32 h = man >> shift;
        u32 rem = man & ((1u << shift) - 1);
        u32 half = 1u << (shift - 1);
        if (rem > half || (rem == half && (h & 1))) h++;
        return (u16)(sign | h);
    }
    u32 h = ((u32)e << 10) | (man >> 13);
    u32 rem = man & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1))) h++;  // may carry into exponent: correct
    return (u16)(sign | h);
}

float f16_to_f32(u16 h) {
    u32 sign = (u32)(h & 0x8000u) << 16;
    u32 exp = (h >> 10) & 0x1Fu;
    u32 man = h & 0x3FFu;
    u32 x;
    if (exp == 0) {
        if (!man) x = sign;
        else {
            int e = -1;
            do { man <<= 1; e++; } while (!(man & 0x400u));
            man &= 0x3FFu;
            x = sign | ((u32)(127 - 15 - e) << 23) | (man << 13);
        }
    } else if (exp == 31) {
        x = sign | 0x7F800000u | (man << 13);
    } else {
        x = sign | ((exp - 15 + 127) << 23) | (man << 13);
    }
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}

void parallel_for(size_t n, unsigned threads, const std::function<void(size_t)> &fn) {
    if (!threads) threads = std::max(1u, std::thread::hardware_concurrency());
    if (threads > n) threads = (unsigned)std::max<size_t>(1, n);
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (;;) {
            size_t i = next.fetch_add(1);
            if (i >= n) break;
            fn(i);
        }
    };
    std::vector<std::thread> ts;
    for (unsigned t = 1; t < threads; t++) ts.emplace_back(work);
    work();
    for (auto &t : ts) t.join();
}

std::string json_escape(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back((char)c); }
        else if (c < 0x20) o += fmt("\\u%04x", c);
        else o.push_back((char)c);
    }
    return o;
}

std::string fmt(const char *f, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    int n = std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    if (n < (int)sizeof buf) return std::string(buf, n > 0 ? (size_t)n : 0);
    std::string s((size_t)n + 1, '\0');
    va_start(ap, f);
    std::vsnprintf(&s[0], s.size(), f, ap);
    va_end(ap);
    s.resize((size_t)n);
    return s;
}

}  // namespace oska
