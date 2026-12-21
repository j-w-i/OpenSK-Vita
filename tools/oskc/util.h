// B1 asset-compiler utilities: byte reader, path normalisation, half floats, thread pool, timing, JSON.
// Namespace oska ("osk assets") so B2's converter sources in the same library never collide.
#pragma once

#include <osk/types.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace oska {

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Bounds-checked little-endian reader over a byte span. Throws ParseError on overrun.
class Reader {
public:
    Reader(const u8 *p, size_t n) : p_(p), n_(n) {}
    size_t pos() const { return pos_; }
    size_t size() const { return n_; }
    size_t left() const { return n_ - pos_; }
    void seek(size_t at) {
        if (at > n_) throw ParseError("seek past end");
        pos_ = at;
    }
    void skip(size_t k) { need(k); pos_ += k; }
    const u8 *ptr() const { return p_ + pos_; }
    void bytes(void *dst, size_t k) { need(k); std::memcpy(dst, p_ + pos_, k); pos_ += k; }
    template <class T> T get() { T v; bytes(&v, sizeof v); return v; }
    u8 u8_() { return get<u8>(); }
    u16 u16_() { return get<u16>(); }
    u32 u32_() { return get<u32>(); }
    s32 s32_() { return get<s32>(); }
    u64 u64_() { return get<u64>(); }
    f32 f32_() { return get<f32>(); }
    std::string str(size_t k) {
        need(k);
        std::string s((const char *)p_ + pos_, k);
        pos_ += k;
        while (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }
    void need(size_t k) const {
        if (k > n_ - pos_) throw ParseError("read past end (need " + std::to_string(k) + " at " +
                                            std::to_string(pos_) + "/" + std::to_string(n_) + ")");
    }

private:
    const u8 *p_;
    size_t n_;
    size_t pos_ = 0;
};

bool read_file(const std::string &path, std::vector<u8> &out);
bool write_file(const std::string &path, const void *data, size_t size);
bool write_text(const std::string &path, const std::string &s);
std::vector<std::string> read_lines(const std::string &path);  // trims, skips empty and '#' lines
bool file_exists(const std::string &path);
// `path` as the disk spells its last name: on a case-sensitive disk "Skyrim - Voices.bsa" can be "skyrim - voices.bsa".
// The path itself when it is there, or when nothing matches.
std::string path_any_case(const std::string &path);
void make_dirs(const std::string &path);

// Normalised data-relative path: lowercase, '/', no leading "data/" or '/'. Matches osk_path_key.
std::string norm_path(const std::string &p);
// Texture path as referenced by a NIF -> normalised path with "textures/" prefix.
std::string norm_texture_path(const std::string &p);
bool starts_with(const std::string &s, const std::string &prefix);
bool ends_with(const std::string &s, const std::string &suffix);

u16 f32_to_f16(float f);  // round-to-nearest-even, handles inf/nan/denormals
float f16_to_f32(u16 h);

// Runs fn(i) for i in [0, n) on `threads` std::threads (0 = hardware concurrency).
void parallel_for(size_t n, unsigned threads, const std::function<void(size_t)> &fn);

struct Timer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    double sec() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
};

std::string json_escape(const std::string &s);
std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));

}  // namespace oska
