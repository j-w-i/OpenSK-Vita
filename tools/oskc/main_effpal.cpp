// osk-effpal: effect gradient palettes -> effpal.osk (osk/effpal.h). T-EFFECT2.
//
//   osk-effpal --data <Skyrim/Data> [--out effpal.osk] [--layers list.txt] [--rms 0.055] [--max 0.19] [--bsa "Skyrim - Textures.bsa"]
//
// Also the mean colours of the plants' diffuse textures and of the bodies' soft, rim and back light (osk/effpal.h). Opens the install READ-ONLY. Fits every textures/[dlc..]/effects/gradients/*.dds with rgb = bilinear(u, v) by least squares and
// lists the ones under both error limits. --layers: for osk-tex, the textures of what stands still with two layers (shader type 11:
// ice walls, glaciers, windows; subspec.h Layered). Prints every palette with its error.
#include "bc_codec.h"
#include "bsa.h"
#include "dds.h"
#include "mesh.h"
#include "nif.h"
#include "subspec.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/effpal.h>
#include <osk/hash.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace osk;
using namespace oska;

namespace {

// Solves the 4x4 system A x = b in place (Gauss with pivoting). false = singular.
bool solve4(double A[4][4], double b[4]) {
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (std::fabs(A[r][c]) > std::fabs(A[p][c])) p = r;
        if (std::fabs(A[p][c]) < 1e-12) return false;
        std::swap(A[p], A[c]);
        std::swap(b[p], b[c]);
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            const double k = A[r][c] / A[c][c];
            for (int j = c; j < 4; j++) A[r][j] -= k * A[c][j];
            b[r] -= k * b[c];
        }
    }
    for (int c = 0; c < 4; c++) b[c] /= A[c][c];
    return true;
}

// The textures the soft-lit plants use as their own subsurface map (osk-nifdump over every mesh: 54 textures).
bool plant_diffuse(const std::string &p) {
    if (p.size() < 5 || p.compare(p.size() - 4, 4, ".dds") != 0) return false;
    if (p.rfind("textures/plants/", 0) != 0 && p.rfind("textures/landscape/trees/", 0) != 0 &&
        p.rfind("textures/landscape/plants/", 0) != 0 && p.rfind("textures/landscape/grass/", 0) != 0)
        return false;
    for (const char *s : {"_n.dds", "_sk.dds", "_s.dds", "_m.dds", "_g.dds", "_e.dds", "_p.dds"})
        if (p.size() > std::strlen(s) && p.compare(p.size() - std::strlen(s), std::string::npos, s) == 0) return false;
    return true;
}

// Every file that no later archive replaces, archive by archive.
std::vector<BsaFile> visible(const BsaSet &set) {
    std::vector<BsaFile> o;
    for (const auto &a : set.archives())
        for (const BsaFile &f : a->files())
            if (const BsaArchive *owner = nullptr; set.find(f.path, &owner) && owner == a.get()) o.push_back(f);
    return o;
}

// A texture as 64 x 64 mean colours (rgb 0..1 and alpha), empty = not there or not readable.
std::vector<float> small(BsaSet &bsa, const std::string &path) {
    std::vector<float> o;
    const BsaFile *f = path.empty() ? nullptr : bsa.find(path);
    std::vector<u8> bytes;
    DdsImage img;
    std::string err;
    if (!f || !bsa.extract(path, bytes, &err) || !dds_parse(bytes.data(), bytes.size(), img, err) || img.faces.empty() || img.faces[0].empty()) return o;
    const DdsLevel *l = &img.faces[0][0];
    for (const DdsLevel &m : img.faces[0]) if (m.width >= 64 && m.height >= 64) l = &m;
    const u32 w = l->width, h = l->height;
    std::vector<u8> px((size_t)w * h * 4);
    const int fmt = img.format == DdsFormat::BC1 ? 1 : img.format == DdsFormat::BC2 ? 2 : img.format == DdsFormat::BC3 ? 3 : 0;
    if (fmt) bc_decode_image(fmt, l->data.data(), w, h, px.data());
    else if (img.format == DdsFormat::RGBA8) std::memcpy(px.data(), l->data.data(), px.size());
    else return o;
    o.assign(64 * 64 * 4, 0.f);
    for (u32 y = 0; y < 64; y++)
        for (u32 x = 0; x < 64; x++) {
            const u32 x0 = x * w / 64, x1 = std::max(x0 + 1, (x + 1) * w / 64), y0 = y * h / 64, y1 = std::max(y0 + 1, (y + 1) * h / 64);
            for (u32 b = y0; b < y1; b++)
                for (u32 a = x0; a < x1; a++)
                    for (int c = 0; c < 4; c++) o[(y * 64 + x) * 4 + c] += px[((size_t)b * w + a) * 4 + c] / (255.f * (x1 - x0) * (y1 - y0));
        }
    return o;
}
// colour x (light + k x map): the mean of the map that keeps the total, where the skin is brightest it counts most
void edge_mean(const std::vector<float> &skin, const std::vector<float> &map, u8 out[3]) {
    for (int c = 0; c < 3; c++) {
        double n = 0, d = 0;
        for (size_t i = 0; i < map.size() / 4; i++) {
            const double a = skin.empty() ? 1.0 : skin[i * 4 + c] + 1e-3;
            n += a * map[i * 4 + c];
            d += a;
        }
        out[c] = (u8)std::lround(d > 0 ? std::min(n / d, 1.0) * 255.0 : 0.0);
    }
}
// The bodies with soft, rim or back light (osk/effpal.h).
size_t edges(BsaSet &tex, const std::string &meshes, std::vector<OskEffPal> &list) {
    BsaSet bsa;
    if (!bsa.open_with_plugins(meshes)) return 0;
    std::map<u64, OskEffPal> found;
    std::map<std::string, std::vector<float>> had;
    auto get = [&](const std::string &p) -> const std::vector<float> & {
        auto it = had.find(p);
        return it != had.end() ? it->second : had[p] = small(tex, p);
    };
    for (const BsaFile &f : visible(bsa)) {
        if (f.path.size() < 4 || f.path.compare(f.path.size() - 4, 4, ".nif") != 0 || f.path.find("facegendata") != std::string::npos) continue;
        if (f.path.rfind("meshes/actors/", 0) != 0 && f.path.rfind("meshes/armor/", 0) != 0 && f.path.rfind("meshes/clothes/", 0) != 0) continue;
        std::vector<u8> bytes;
        std::string err;
        NifFile nif;
        NifParseOptions opt;
        opt.skinned = true;
        if (!bsa.extract(f.path, bytes, &err) || !nif_parse(bytes.data(), bytes.size(), opt, nif, err)) continue;
        for (const NifGeom &g : nif.geoms) {
            const NifMaterial &m = g.mat;
            if (m.kind != NifMaterial::LIGHTING || !(m.flags2 & 0x0E000000u) || m.shader_type == 4 || m.shader_type == 5 || m.shader_type == 16) continue;
            const std::string d = norm_texture_path(m.textures[0]), n = norm_texture_path(m.textures[1]);
            OskEffPal e{};
            if (m.flags2 & 0x06000000u) edge_mean(get(d), get(norm_texture_path(m.textures[2])), e.corner[0]);
            if (m.flags2 & 0x08000000u) edge_mean(get(d), get(norm_texture_path(m.textures[7])), e.corner[1]);
            if (!(e.corner[0][0] | e.corner[0][1] | e.corner[0][2] | e.corner[1][0] | e.corner[1][1] | e.corner[1][2])) continue;
            for (const std::string &p : {d, n}) {
                if (p.empty()) continue;
                e.palette_key = osk_edge_key(osk_path_key(p.c_str()));
                auto [it, fresh] = found.emplace(e.palette_key, e);
                for (int k = 0; k < 2; k++) // (another shape has the same skin with the other light)
                    if (u8 *c = it->second.corner[k]; !(c[0] | c[1] | c[2])) std::memcpy(c, e.corner[k], 3);
                if (fresh && p == d)
                    std::printf("%-60s edge %3u %3u %3u back %3u %3u %3u\n", p.c_str(), e.corner[0][0], e.corner[0][1], e.corner[0][2], e.corner[1][0],
                                e.corner[1][1], e.corner[1][2]);
            }
        }
    }
    for (const auto &k : found) list.push_back(k.second);
    return found.size();
}

// The materials with multi-layer parallax of what stands still, one per outer texture and normal map (its most frequent layers).
bool layers(const std::string &meshes, const std::string &out) {
    BsaSet bsa;
    if (!bsa.open_with_plugins(meshes)) return false;
    std::map<std::pair<std::string, std::string>, std::map<std::string, u32>> found;
    for (const BsaFile &f : visible(bsa)) {
        if (f.path.size() < 4 || f.path.compare(f.path.size() - 4, 4, ".nif") != 0 || f.path.rfind("meshes/actors/", 0) == 0 ||
            f.path.rfind("meshes/shadertests/", 0) == 0) continue;
        std::vector<u8> bytes;
        std::string err;
        NifFile nif;
        if (!bsa.extract(f.path, bytes, &err) || !nif_parse(bytes.data(), bytes.size(), NifParseOptions(), nif, err)) continue;
        for (const NifGeom &g : nif.geoms) {
            const NifMaterial &m = g.mat;
            const std::string outer = norm_texture_path(m.textures[0]), inner = norm_texture_path(m.textures[6]), n = norm_texture_path(m.textures[1]);
            if (m.kind != NifMaterial::LIGHTING || m.shader_type != 11 || outer.empty() || inner.empty() || n.empty()) continue;
            found[{outer, n}][layered_path({outer, inner, norm_texture_path(m.textures[4]), m.parallax[2], m.parallax[3], m.env_scale, n})]++;
        }
    }
    FILE *o = std::fopen(out.c_str(), "wb");
    if (!o) return false;
    for (const auto &k : found) {
        const auto *best = &*k.second.begin();
        for (const auto &v : k.second) if (v.second > best->second) best = &v;
        std::fprintf(o, "%s\n", best->first.c_str());
    }
    std::printf("%s: %zu layered materials\n", out.c_str(), found.size());
    return std::fclose(o) == 0;
}

} // namespace

int main(int argc, char **argv) {
    std::string data_dir, layer_list, out = "effpal.osk", bsa_name = "Skyrim - Textures.bsa";
    double lim_rms = 0.055, lim_max = 0.19;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data_dir = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--layers" && i + 1 < argc) layer_list = argv[++i];
        else if (a == "--bsa" && i + 1 < argc) bsa_name = argv[++i];
        else if (a == "--rms" && i + 1 < argc) lim_rms = std::atof(argv[++i]);
        else if (a == "--max" && i + 1 < argc) lim_max = std::atof(argv[++i]);
        else { data_dir.clear(); break; }
    }
    if (data_dir.empty()) {
        std::fprintf(stderr, "usage: osk-effpal --data <Skyrim Data dir> [--out effpal.osk] [--rms R] [--max M] [--bsa name]\n");
        return 2;
    }
    BsaSet bsa;
    if (!bsa.open_with_plugins(data_dir + "/" + bsa_name)) { std::fprintf(stderr, "error: cannot open %s\n", bsa_name.c_str()); return 1; }
    if (!layer_list.empty() && !layers(data_dir + "/Skyrim - Meshes.bsa", layer_list)) { std::fprintf(stderr, "error: cannot write %s\n", layer_list.c_str()); return 1; }
    std::vector<OskEffPal> list;
    size_t plants = 0;
    for (const BsaFile &f : visible(bsa)) {
        const bool plant = plant_diffuse(f.path);
        if (!plant && (f.path.find("/effects/gradients/") == std::string::npos || f.path.size() < 4 ||
                       f.path.compare(f.path.size() - 4, 4, ".dds") != 0))
            continue;
        std::vector<u8> bytes;
        DdsImage img;
        std::string err;
        if (!bsa.extract(f.path, bytes, &err) || !dds_parse(bytes.data(), bytes.size(), img, err) || img.faces.empty() || img.faces[0].empty()) {
            std::printf("%-60s unreadable: %s\n", f.path.c_str(), err.c_str());
            continue;
        }
        const DdsLevel &l = img.faces[0][0];
        const u32 w = l.width, h = l.height;
        std::vector<u8> px((size_t)w * h * 4);
        const int fmt = img.format == DdsFormat::BC1 ? 1 : img.format == DdsFormat::BC2 ? 2 : img.format == DdsFormat::BC3 ? 3 : 0;
        if (fmt) bc_decode_image(fmt, l.data.data(), w, h, px.data());
        else if (img.format == DdsFormat::RGBA8) std::memcpy(px.data(), l.data.data(), px.size());
        else { std::printf("%-60s format not handled\n", f.path.c_str()); continue; }
        if (plant) { /* colour x (light + soft x colour): the mean that keeps the total, sum(a c c) / sum(a c) */
            double n[3] = {}, d[3] = {};
            for (size_t i = 0; i < (size_t)w * h; i++)
                for (int c = 0; c < 3; c++) {
                    const double v = px[i * 4 + c] / 255.0, al = px[i * 4 + 3];
                    n[c] += al * v * v;
                    d[c] += al * v;
                }
            OskEffPal e{};
            e.palette_key = osk_path_key(f.path.c_str());
            for (int c = 0; c < 3; c++)
                for (int k = 0; k < 4; k++) e.corner[k][c] = (u8)std::lround(d[c] > 0 ? n[c] / d[c] * 255.0 : 255.0);
            std::printf("%-60s plant %3u %3u %3u\n", f.path.c_str(), e.corner[0][0], e.corner[0][1], e.corner[0][2]);
            list.push_back(e);
            plants++;
            continue;
        }
        // least squares on the corner weights (1-g)(1-v), (1-g)v, g(1-v), gv
        double A[4][4] = {}, B[3][4] = {};
        auto weights = [&](u32 x, u32 y, double o[4]) {
            const double g = (x + 0.5) / w, v = (y + 0.5) / h;
            o[0] = (1 - g) * (1 - v); o[1] = (1 - g) * v; o[2] = g * (1 - v); o[3] = g * v;
        };
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                double k[4];
                weights(x, y, k);
                const u8 *p = &px[((size_t)y * w + x) * 4];
                for (int i = 0; i < 4; i++) {
                    for (int j = 0; j < 4; j++) A[i][j] += k[i] * k[j];
                    for (int c = 0; c < 3; c++) B[c][i] += k[i] * p[c] / 255.0;
                }
            }
        OskEffPal e{};
        e.palette_key = osk_path_key(f.path.c_str());
        bool ok = true;
        for (int c = 0; c < 3; c++) {
            double M[4][4];
            std::memcpy(M, A, sizeof M);
            if (!solve4(M, B[c])) { ok = false; break; }
            for (int i = 0; i < 4; i++) e.corner[i][c] = (u8)std::lround(std::clamp(B[c][i], 0.0, 1.0) * 255.0);
        }
        if (!ok) continue;
        double sum = 0, mx = 0;
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                double k[4];
                weights(x, y, k);
                const u8 *p = &px[((size_t)y * w + x) * 4];
                for (int c = 0; c < 3; c++) {
                    double d = -(double)p[c];
                    for (int i = 0; i < 4; i++) d += k[i] * e.corner[i][c];
                    d = std::fabs(d) / 255.0;
                    sum += d * d;
                    mx = std::max(mx, d);
                }
            }
        const double rms = std::sqrt(sum / (3.0 * w * h));
        const bool take = rms <= lim_rms && mx <= lim_max;
        e.rms = (u16)std::lround(std::min(rms, 1.0) * 65535);
        e.max_err = (u16)std::lround(std::min(mx, 1.0) * 65535);
        std::printf("%-60s rms %.3f max %.3f %s\n", f.path.c_str(), rms, mx, take ? "FIT" : "-");
        if (take) list.push_back(e);
    }
    const size_t rims = edges(bsa, data_dir + "/Skyrim - Meshes.bsa", list);
    std::sort(list.begin(), list.end(), [](const OskEffPal &a, const OskEffPal &b) { return a.palette_key < b.palette_key; });
    OskEffPalHeader h{};
    h.magic = OSK_EFFPAL_MAGIC;
    h.version = OSK_EFFPAL_VERSION;
    h.count = (u32)list.size();
    std::vector<u8> payload((const u8 *)&h, (const u8 *)&h + sizeof h);
    payload.insert(payload.end(), (const u8 *)list.data(), (const u8 *)(list.data() + list.size()));
    PakWriter pw;
    if (!pw.open(out) ||
        !pw.add(osk_path_key(OSK_EFFPAL_KEY_PATH), OSK_ASSET_RAW, payload.data(), payload.size(), OSK_EFFPAL_KEY_PATH) ||
        !pw.finish()) {
        std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
        return 1;
    }
    std::printf("wrote %s: %zu palettes fitted, %zu plant colours, %zu edge lights\n", out.c_str(), list.size() - plants - rims, plants, rims);
    return 0;
}
