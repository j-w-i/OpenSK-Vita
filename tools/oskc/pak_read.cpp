#include "pak_read.h"

#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#define seek64(f, at, whence) _fseeki64(f, (long long)(at), whence) // long has 32 bits there; a pak may pass 2 GB
#else
#define seek64(f, at, whence) fseeko(f, (off_t)(at), whence)
#endif

namespace oska {

PakReader::~PakReader() {
    if (f_) std::fclose((FILE *)f_);
}

bool PakReader::open(const std::string &path, std::string *err) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    OskPakHeader h{};
    if (std::fread(&h, sizeof h, 1, f) != 1 || h.magic != OSK_PAK_MAGIC || h.version != OSK_PAK_VERSION) {
        std::fclose(f);
        if (err) *err = "not an OSKP v1: " + path;
        return false;
    }
    toc_.resize(h.entry_count);
    if (seek64(f, h.toc_offset, SEEK_SET) != 0 ||
        (h.entry_count && std::fread(toc_.data(), sizeof(OskPakEntry), toc_.size(), f) != toc_.size())) {
        std::fclose(f);
        toc_.clear();
        if (err) *err = "short TOC: " + path;
        return false;
    }
    std::sort(toc_.begin(), toc_.end(), [](const OskPakEntry &a, const OskPakEntry &b) { return a.key < b.key; });
    if (f_) std::fclose((FILE *)f_);
    f_ = f;
    return true;
}

const OskPakEntry *PakReader::find(u64 key) const {
    auto it = std::lower_bound(toc_.begin(), toc_.end(), key, [](const OskPakEntry &e, u64 k) { return e.key < k; });
    return it != toc_.end() && it->key == key ? &*it : nullptr;
}

bool PakReader::read(u64 key, std::vector<u8> &out, std::string *err) const {
    const OskPakEntry *e = find(key);
    if (!e) { if (err) *err = "key not in pak"; return false; }
    if (e->flags & OSK_PAK_F_LZ4) { if (err) *err = "compressed entry not supported"; return false; }
    out.resize(e->size);
    FILE *f = (FILE *)f_;
    if (seek64(f, e->offset, SEEK_SET) != 0 || (e->size && std::fread(out.data(), 1, e->size, f) != e->size)) {
        if (err) *err = "short payload read";
        return false;
    }
    return true;
}

}  // namespace oska
