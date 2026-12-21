// ESM/ESP reader implementation. See esm_reader.h.
#include "esm_reader.h"
#include "strings_table.h"
#include "util.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace osk {
namespace esm {

namespace {
inline u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
inline u16 rd16(const u8 *p) { u16 v; std::memcpy(&v, p, 2); return v; }
constexpr u32 kHeaderSize = 24;  // record and group headers (Skyrim)

std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
void set_err(std::string *err, const std::string &m) { if (err) *err = m; }

bool split_subrecords(const u8 *p, size_t n, std::vector<Subrecord> &out) {
    out.clear();
    size_t i = 0;
    u32 big = 0;
    while (i + 6 <= n) {
        u32 type = rd32(p + i);
        u32 size = rd16(p + i + 4);
        i += 6;
        if (type == tag("XXXX") && size == 4 && i + 4 <= n) {
            big = rd32(p + i);
            i += 4;
            continue;
        }
        if (big) { size = big; big = 0; }
        if (i + size > n) return false;
        out.push_back({type, p + i, size});
        i += size;
    }
    return i == n;
}
}  // namespace

std::string tag_str(u32 t) {
    char s[5] = {(char)(t & 0xff), (char)((t >> 8) & 0xff), (char)((t >> 16) & 0xff), (char)(t >> 24), 0};
    return s;
}

Plugin::~Plugin() {
    if (map_base) munmap(map_base, map_size);
}

LoadOrder::LoadOrder() = default;
LoadOrder::~LoadOrder() = default;

static std::string base_name(const std::string &path) {
    size_t s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}

bool LoadOrder::add_file(const std::string &path, std::string *err) {
    int fd = ::open(oska::path_any_case(path).c_str(), O_RDONLY);
    if (fd < 0) { set_err(err, "cannot open " + path); return false; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)kHeaderSize) {
        ::close(fd);
        set_err(err, "cannot stat or too small: " + path);
        return false;
    }
    void *m = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (m == MAP_FAILED) { set_err(err, "mmap failed: " + path); return false; }
    auto p = std::make_unique<Plugin>();
    p->name = base_name(path);
    p->path = path;
    p->map_base = m;
    p->map_size = (size_t)st.st_size;
    p->data = (const u8 *)m;
    p->size = (size_t)st.st_size;
    p->load_index = (u16)plugins_.size();
    plugins_.push_back(std::move(p));
    return true;
}

bool LoadOrder::add_bytes(const std::string &name, std::vector<u8> bytes, std::string *) {
    auto p = std::make_unique<Plugin>();
    p->name = name;
    p->path = name;
    p->owned = std::move(bytes);
    p->data = p->owned.data();
    p->size = p->owned.size();
    p->load_index = (u16)plugins_.size();
    plugins_.push_back(std::move(p));
    return true;
}

u32 LoadOrder::resolve(u16 plugin_load_index, u32 local) const {
    if (local == 0) return 0;
    const Plugin &p = *plugins_[plugin_load_index];
    u32 idx = local >> 24;
    u32 load = idx < p.master_load_index.size() ? p.master_load_index[idx] : p.load_index;
    return (local & 0x00FFFFFFu) | (load << 24);
}

bool LoadOrder::build(std::string *err) {
    records_.clear();
    winner_.clear();
    for (auto &pp : plugins_) {
        Plugin &p = *pp;
        // TES4 header record.
        if (p.size < kHeaderSize || rd32(p.data) != tag("TES4")) { set_err(err, p.name + ": not a TES4 plugin"); return false; }
        u32 hsize = rd32(p.data + 4);
        p.header_flags = rd32(p.data + 8);
        if (kHeaderSize + hsize > p.size) { set_err(err, p.name + ": truncated header"); return false; }
        std::vector<Subrecord> subs;
        if (!split_subrecords(p.data + kHeaderSize, hsize, subs)) { set_err(err, p.name + ": bad TES4 subrecords"); return false; }
        p.masters.clear();
        for (const auto &s : subs)
            if (s.type == tag("MAST")) p.masters.emplace_back((const char *)s.data, strnlen((const char *)s.data, s.size));
        p.master_load_index.clear();
        for (const auto &m : p.masters) {
            int found = -1;
            for (size_t i = 0; i < p.load_index; i++)
                if (lower(plugins_[i]->name) == lower(m)) found = (int)i;
            if (found < 0) { set_err(err, p.name + ": master not loaded before it: " + m); return false; }
            p.master_load_index.push_back((u16)found);
        }
        if (!parse_plugin(p, err)) return false;
    }
    winner_.reserve(records_.size());
    for (u32 i = 0; i < records_.size(); i++) winner_[records_[i].form_id] = i;  // later plugin overrides
    return true;
}

bool LoadOrder::parse_plugin(Plugin &p, std::string *err) {
    u32 hsize = rd32(p.data + 4);
    const u8 *beg = p.data + kHeaderSize + hsize;
    return walk(p, beg, p.data + p.size, 0, 0, -1, 0, 0, 0, err);
}

bool LoadOrder::walk(Plugin &p, const u8 *beg, const u8 *end, u32 world, u32 cell, s8 kind, s16 bx, s16 by,
                     int depth, std::string *err) {
    if (depth > 16) { set_err(err, p.name + ": group nesting too deep"); return false; }
    const u8 *q = beg;
    // Within a world-children / block group the most recent CELL record is the parent of the following
    // cell-children group (its label also carries the cell form id; we use the label, resolved).
    while (q + kHeaderSize <= end) {
        u32 type = rd32(q);
        u32 size = rd32(q + 4);
        if (type == tag("GRUP")) {
            if (size < kHeaderSize || q + size > end) { set_err(err, p.name + ": bad group size"); return false; }
            groups_++;
            u32 label = rd32(q + 8);
            s32 gtype = (s32)rd32(q + 12);
            u32 w = world, c = cell;
            s8 k = kind;
            s16 nbx = bx, nby = by;
            switch (gtype) {
            case GRP_WORLD_CHILDREN: w = resolve(p.load_index, label); c = 0; k = -1; break;
            case GRP_CELL_CHILDREN: c = resolve(p.load_index, label); k = -1; break;
            case GRP_CELL_PERSISTENT: k = GRP_CELL_PERSISTENT; break;
            case GRP_CELL_TEMPORARY: k = GRP_CELL_TEMPORARY; break;
            case GRP_CELL_VISIBLE_DISTANT: k = GRP_CELL_VISIBLE_DISTANT; break;
            case GRP_EXTERIOR_BLOCK:
            case GRP_EXTERIOR_SUBBLOCK:
                nby = (s16)(label & 0xffff);  // label = (s16 y, s16 x) per UESP
                nbx = (s16)(label >> 16);
                c = 0; k = -1;
                break;
            case GRP_INTERIOR_BLOCK:
            case GRP_INTERIOR_SUBBLOCK: w = 0; c = 0; k = -1; break;
            case GRP_TOP: w = 0; c = 0; k = -1; break;
            default: break;
            }
            if (!walk(p, q + kHeaderSize, q + size, w, c, k, nbx, nby, depth + 1, err)) return false;
            q += size;
            continue;
        }
        if ((size_t)(end - q) < kHeaderSize + (size_t)size) { set_err(err, p.name + ": truncated record " + tag_str(type)); return false; }
        Record r;
        r.type = type;
        r.flags = rd32(q + 8);
        r.form_id = resolve(p.load_index, rd32(q + 12));
        r.parent_world = world;
        r.parent_cell = cell;
        r.group_kind = kind;
        r.body = q + kHeaderSize;
        r.body_size = size;
        r.plugin = p.load_index;
        r.block_x = bx;
        r.block_y = by;
        // CELL records inside a world-children group belong to that world; the persistent world cell too.
        records_.push_back(r);
        q += kHeaderSize + size;
    }
    if (q != end) { set_err(err, p.name + ": trailing bytes in group"); return false; }
    return true;
}

std::vector<const Record *> LoadOrder::occurrences(u32 form_id) const {
    std::vector<const Record *> v;
    for (const auto &r : records_) if (r.form_id == form_id) v.push_back(&r);
    return v;
}

bool LoadOrder::read(const Record &r, RecordData &out, std::string *err) const {
    out.ok_ = false;
    out.subs_.clear();
    const u8 *p = r.body;
    size_t n = r.body_size;
    if (r.compressed()) {
        if (n < 4) { set_err(err, "compressed record too small"); return false; }
        u32 raw = rd32(p);
        out.inflated_.resize(raw);
        uLongf dl = raw;
        int zr = uncompress(out.inflated_.data(), &dl, p + 4, (uLong)(n - 4));
        if (zr != Z_OK || dl != raw) {
            set_err(err, "zlib inflate failed for " + tag_str(r.type));
            return false;
        }
        inflated_bytes_ += raw;
        p = out.inflated_.data();
        n = raw;
    } else {
        out.inflated_.clear();
    }
    if (!split_subrecords(p, n, out.subs_)) { set_err(err, "bad subrecords in " + tag_str(r.type)); return false; }
    out.ok_ = true;
    return true;
}

const Record *LoadOrder::find_by_editor_id(u32 type, const std::string &edid) const {
    auto it = edid_cache_.find(type);
    if (it == edid_cache_.end()) {
        auto &m = edid_cache_[type];
        RecordData d;
        for (u32 i = 0; i < records_.size(); i++) {
            const Record &r = records_[i];
            if (r.type != type) continue;
            if (winner(r.form_id) != &r) continue;
            if (!read(r, d)) continue;
            std::string e = d.zstring(tag("EDID"));
            if (!e.empty()) m[lower(e)] = i;
        }
        it = edid_cache_.find(type);
    }
    auto j = it->second.find(lower(edid));
    return j == it->second.end() ? nullptr : &records_[j->second];
}

std::string LoadOrder::lstring(const Record &r, const RecordData &d, u32 sub_type) const {
    const Subrecord *s = d.find(sub_type);
    if (!s) return {};
    const Plugin &p = *plugins_[r.plugin];
    if (p.localized()) {
        if (s->size < 4 || !strings_) return {};
        u32 id = rd32(s->data);
        return strings_->lookup(p.name, id);
    }
    return strings_ ? strings_->inline_text(s->data, s->size) : std::string((const char *)s->data, strnlen((const char *)s->data, s->size));
}

std::string normalize_asset_path(const std::string &in, const char *root) {
    std::string s;
    s.reserve(in.size() + 16);
    for (char c : in) {
        if (c == '\\') c = '/';
        s.push_back((char)std::tolower((unsigned char)c));
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == '/' || s[i] == ' ')) i++;
    s = s.substr(i);
    if (s.compare(0, 5, "data/") == 0) s = s.substr(5);
    while (!s.empty() && s[0] == '/') s.erase(0, 1);
    // collapse duplicate separators
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        if (c == '/' && !o.empty() && o.back() == '/') continue;
        o.push_back(c);
    }
    if (o.empty()) return o;
    std::string r = root;  // e.g. "meshes/"
    if (o.compare(0, r.size(), r) != 0) o = r + o;
    return o;
}

}  // namespace esm
}  // namespace osk
