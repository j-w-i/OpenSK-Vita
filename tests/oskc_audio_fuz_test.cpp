// Voices on their way from the archives to PCM (issues #6 / #7): FUZ with and without lip data, plain xWMA and WAV in
// compressed and uncompressed BSAs, with and without embedded names (flag 0x100); the voice archive of each language;
// xWMA files whose header carries a false bit rate. Synthetic bytes only; ffmpeg is a stub script.
#include "audio_encode.h"
#include "bsa.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using Bytes = std::vector<u8>;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(c)                                                             \
    do {                                                                     \
        if (!(c)) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

template <class T> static void put(Bytes &b, T v) {
    const u8 *p = (const u8 *)&v;
    b.insert(b.end(), p, p + sizeof v);
}
static void put(Bytes &b, const std::string &s) { b.insert(b.end(), s.begin(), s.end()); }
static void put(Bytes &b, const Bytes &s) { b.insert(b.end(), s.begin(), s.end()); }
static void chunk(Bytes &b, const char *id, const Bytes &body) {
    put(b, std::string(id, 4));
    put(b, (u32)body.size());
    put(b, body);
    if (body.size() & 1) b.push_back(0);
}
static Bytes riff(const char *form, const Bytes &chunks) {
    Bytes b;
    put(b, std::string("RIFF"));
    put(b, (u32)(4 + chunks.size()));
    put(b, std::string(form, 4));
    put(b, chunks);
    return b;
}

// Bytes that a text-mode pipe or file would damage.
static Bytes binary(size_t n, u32 seed) {
    static const u8 bad[] = {0x0D, 0x0A, 0x1A, 0x00, 0x0A, 0xFF, 0x0D};
    Bytes b(n);
    for (size_t i = 0; i < n; i++) b[i] = i % 3 ? (u8)(i * 31 + seed) : bad[(i / 3 + seed) % sizeof bad];
    return b;
}

static constexpr u32 kPackets = 5, kBlock = 1280, kFramesPerPacket = 16384; // 1280 bytes of 20 kbit/s at 32 kHz
static Bytes make_xwm(u32 avg_bytes, u32 seed = 1) {
    Bytes f, d, all;
    put(f, (u16)0x161);
    put(f, (u16)1);
    put(f, (u32)32000);
    put(f, avg_bytes);
    put(f, (u16)kBlock);
    put(f, (u16)16);
    put(f, (u16)0);
    for (u32 i = 1; i <= kPackets; i++) put(d, (u32)(i * kFramesPerPacket * 2));
    chunk(all, "fmt ", f);
    chunk(all, "dpds", d);
    chunk(all, "data", binary(kPackets * kBlock, seed));
    return riff("XWMA", all);
}
static Bytes make_wav() {
    Bytes f, s, all;
    put(f, (u16)1);
    put(f, (u16)1);
    put(f, (u32)22050);
    put(f, (u32)44100);
    put(f, (u16)2);
    put(f, (u16)16);
    for (int i = 0; i < 300; i++) put(s, (s16)(i * 10 - 1500));
    chunk(all, "fmt ", f);
    chunk(all, "data", s);
    return riff("WAVE", all);
}
static Bytes make_fuz(const Bytes &lip, const Bytes &xwm, s32 lie = 0) {
    Bytes b;
    put(b, std::string("FUZE"));
    put(b, (u32)1);
    put(b, (u32)((s32)lip.size() + lie));
    put(b, lip);
    put(b, xwm);
    return b;
}

struct Entry {
    std::string name;
    Bytes data;
    bool flip = false; // stored the other way than the archive's default
};
// BSA v104 with one folder. `named`: the records really begin with their names (what flag 0x100 promises).
static Bytes make_bsa(const std::string &folder, const std::vector<Entry> &files, bool compressed, bool flag100, bool named) {
    std::string names;
    for (const Entry &e : files) names += e.name + '\0';
    Bytes b;
    put(b, std::string("BSA\0", 4));
    put(b, (u32)104);
    put(b, (u32)36);
    put(b, (u32)(3u | (compressed ? 4u : 0u) | (flag100 ? 0x100u : 0u)));
    put(b, (u32)1);
    put(b, (u32)files.size());
    put(b, (u32)(folder.size() + 1));
    put(b, (u32)names.size());
    put(b, (u32)0);
    put(b, (u64)0);
    put(b, (u32)files.size());
    put(b, (u32)(b.size() + 4 + names.size()));
    b.push_back((u8)(folder.size() + 1));
    put(b, folder);
    b.push_back(0);
    u32 at = (u32)(b.size() + files.size() * 16 + names.size());
    std::vector<Bytes> recs;
    for (const Entry &e : files) {
        Bytes r;
        if (named) {
            const std::string full = folder + "\\" + e.name;
            r.push_back((u8)full.size());
            put(r, full);
        }
        if (compressed != e.flip) {
            put(r, (u32)e.data.size());
            uLongf n = compressBound((uLong)e.data.size());
            Bytes z(n);
            CHECK(compress2(z.data(), &n, e.data.data(), (uLong)e.data.size(), 6) == Z_OK);
            z.resize(n);
            put(r, z);
        } else {
            put(r, e.data);
        }
        put(b, (u64)0);
        put(b, (u32)(r.size() | (e.flip ? 0x40000000u : 0u)));
        put(b, at);
        at += (u32)r.size();
        recs.push_back(std::move(r));
    }
    put(b, names);
    for (const Bytes &r : recs) put(b, r);
    return b;
}

static bool is_xwm(const Bytes &file, const Bytes &want, size_t want_lip) {
    const u8 *lip = nullptr, *x = nullptr;
    size_t nl = 0, nx = 0;
    if (!oskaud::split_fuz(file.data(), file.size(), &lip, &nl, &x, &nx)) return false;
    return nl == want_lip && nx == want.size() && !std::memcmp(x, want.data(), nx);
}

static void test_fuz() {
    const Bytes x = make_xwm(2500), lip = binary(333, 5);
    CHECK(is_xwm(make_fuz(lip, x), x, 333));
    CHECK(is_xwm(make_fuz({}, x), x, 0));
    const u8 *l, *p;
    size_t nl, np;
    // a size that leads past or short of the RIFF file (padding), and a bare RIFF file under the .fuz name
    for (s32 lie : {-5, 3, 100000}) {
        const Bytes f = make_fuz(lip, x, lie);
        CHECK(oskaud::split_fuz(f.data(), f.size(), &l, &nl, &p, &np));
        CHECK(np == x.size() && !std::memcmp(p, x.data(), np));
    }
    CHECK(is_xwm(x, x, 0));
    // damaged files are refused, never read past their end
    const Bytes f = make_fuz(lip, x);
    for (size_t n = 0; n < 12 + lip.size() + 12; n++) {
        const Bytes cut(f.begin(), f.begin() + (long)n);
        CHECK(!oskaud::split_fuz(cut.data(), cut.size(), &l, &nl, &p, &np));
    }
}

static void test_archives() {
    const Bytes x = make_xwm(2500), lip = binary(700, 9), wav = make_wav();
    const std::string dir = "sound\\voice\\skyrim.esm\\malenord";
    const std::vector<Entry> files = {{"with_lip.fuz", make_fuz(lip, x)}, {"no_lip.fuz", make_fuz({}, x)}, {"raw.xwm", x},
                                      {"tone.wav", wav}, {"other.fuz", make_fuz(lip, x), true}};
    for (int k = 0; k < 6; k++) {
        const bool compressed = k & 1, flag = k >= 2, named = k == 2 || k == 3; // 4, 5: the flag without the names
        oska::BsaArchive a;
        CHECK(a.open_memory(make_bsa(dir, files, compressed, flag, named)));
        CHECK(a.files().size() == files.size());
        for (const Entry &e : files) {
            const oska::BsaFile *f = a.find("Sound/Voice/Skyrim.esm/MaleNord/" + e.name);
            Bytes got;
            std::string err;
            CHECK(f && a.extract(*f, got, &err));
            if (got != e.data) std::fprintf(stderr, "archive kind %d, %s: %s\n", k, e.name.c_str(), err.c_str());
            CHECK(got == e.data);
        }
        Bytes got;
        const oska::BsaFile *f = a.find("sound/voice/skyrim.esm/malenord/with_lip.fuz");
        CHECK(f && a.extract(*f, got) && is_xwm(got, x, 700));
        oskaud::Pcm pcm;
        std::string err;
        f = a.find("sound/voice/skyrim.esm/malenord/tone.wav");
        CHECK(f && a.extract(*f, got) && oskaud::parse_wav(got.data(), got.size(), pcm, &err));
        CHECK(pcm.rate == 22050 && pcm.frames() == 300 && pcm.samples[0] == -1500 && pcm.samples[299] == 1490);
    }
    // an uncompressed size no deflate stream reaches is refused before it is allocated
    Bytes bad = make_bsa(dir, {{"a.fuz", x}}, true, false, false);
    const u32 huge = 0xFFFFFFF0u;
    oska::BsaArchive probe;
    CHECK(probe.open_memory(bad));
    std::memcpy(&bad[(size_t)probe.files()[0].offset], &huge, 4);
    oska::BsaArchive a;
    Bytes got;
    CHECK(a.open_memory(bad) && !a.extract(a.files()[0], got));
}

static void write_file(const fs::path &p, const Bytes &b) {
    std::ofstream f(p, std::ios::binary);
    f.write((const char *)b.data(), (std::streamsize)b.size());
}

static void test_languages(const fs::path &tmp) {
    const std::string dir = "sound\\voice\\skyrim.esm\\malenord", path = "sound/voice/skyrim.esm/malenord/hello.fuz";
    auto voices = [&](u32 seed) { return make_bsa(dir, {{"hello.fuz", make_fuz({}, make_xwm(4000, seed))}}, false, false, false); };
    auto heard = [&](const fs::path &data, const char *lang) -> Bytes {
        oska::BsaSet s;
        std::string err;
        Bytes b;
        if (!s.open_data_dir(data.string(), {"Voices"}, &err, {}, lang) || !s.extract(path, b)) return {};
        return b;
    };
    auto line = [&](u32 seed) { return make_fuz({}, make_xwm(4000, seed)); };

    const fs::path all = tmp / "all";
    fs::create_directories(all);
    write_file(all / "Skyrim - Voices.bsa", voices(1));
    write_file(all / "Skyrim - Voices_German.bsa", voices(2));
    write_file(all / "Skyrim - Voices_es0.bsa", voices(3));
    write_file(all / "skyrim - voices_FRENCH.BSA", voices(4));
    write_file(all / "Skyrim - VoicesExtra.bsa", voices(5));
    CHECK(heard(all, "English") == line(1));
    CHECK(heard(all, "German") == line(2));
    CHECK(heard(all, "Spanish") == line(3));
    CHECK(heard(all, "French") == line(4));
    CHECK(heard(all, "Italian") == line(1)); // no archive of its own: the game's one language
    CHECK(heard(all, "") == line(1));

    // as Steam delivers it: every language under the neutral name
    const fs::path one = tmp / "one";
    fs::create_directories(one);
    write_file(one / "Skyrim - Voices.bsa", voices(6));
    for (const char *l : {"English", "German", "Spanish", "French"}) CHECK(heard(one, l) == line(6));

    // only under the language's name
    const fs::path own = tmp / "own";
    fs::create_directories(own);
    write_file(own / "Skyrim - Voices_de0.bsa", voices(7));
    CHECK(heard(own, "German") == line(7));
    CHECK(heard(own, "French").empty());
}

static void test_rates() {
    oskaud::XwmInfo i;
    std::string err;
    const Bytes lie = make_xwm(4000); // says 32 kbit/s
    CHECK(oskaud::parse_xwm(lie.data(), lie.size(), i, &err));
    CHECK(i.rate == 32000 && i.channels == 1 && i.avg_bytes == 4000 && i.block_align == kBlock && i.packets == kPackets);
    CHECK(i.frames == kPackets * kFramesPerPacket && i.measured_bps == 20000 && i.payload_size == kPackets * kBlock);
    const std::vector<u32> r = oskaud::xwm_repair_rates(i);
    CHECK(!r.empty() && r[0] == 20000 && std::find(r.begin(), r.end(), 32000u) == r.end());
    const Bytes fixed = oskaud::xwm_with_rate(i, 20000);
    oskaud::XwmInfo j;
    CHECK(oskaud::parse_xwm(fixed.data(), fixed.size(), j, &err));
    CHECK(j.avg_bytes / 2 == 1250 && !j.packets && j.block_align == kBlock && j.payload_size == i.payload_size);
    CHECK(!std::memcmp(j.payload, i.payload, i.payload_size));
    for (size_t n = 0; n < lie.size(); n += 7) { // cut short anywhere: no read past the end
        oskaud::XwmInfo k;
        const Bytes cut(lie.begin(), lie.begin() + (long)n);
        if (oskaud::parse_xwm(cut.data(), cut.size(), k, &err) && k.payload_size) CHECK(!oskaud::xwm_with_rate(k, 20000).empty());
    }
}

#ifndef _WIN32
// The stub behaves as ffmpeg does with WMAv2: the PCM for the rate the stream was made with (2500 bytes/s), errors for
// every other one, and for some of those silence with exit code 0.
static void test_decode(const fs::path &tmp) {
    const Bytes pcm = binary((size_t)kPackets * kFramesPerPacket * 2 + 4096, 3); // the decoder's padding at the end
    write_file(tmp / "pcm", pcm);
    const fs::path log = tmp / "log", stub = tmp / "ffmpeg stub";
    {
        std::ofstream s(stub);
        s << "#!/bin/sh\nin=\"" << tmp.string() << "/in.$$\"\ncat > \"$in\"\n"
          << "avg=$(od -An -tu4 -j28 -N4 \"$in\" | tr -d ' ')\nrm -f \"$in\"\necho \"$avg\" >> \"" << log.string() << "\"\n"
          << "case $avg in\n2500|2501) cat \"" << (tmp / "pcm").string() << "\" ;;\n"
          << "4000|4001) echo 'next_block_len_bits 6 out of range' >&2; head -c 2000 /dev/zero; exit 0 ;;\n"
          << "*) i=0; while [ $i -lt 3000 ]; do echo 'Error submitting packet to decoder: Invalid data' >&2; i=$((i+1)); done; exit 69 ;;\n"
          << "esac\n";
    }
    fs::permissions(stub, fs::perms::owner_all);
    auto runs = [&] {
        std::ifstream f(log);
        int n = 0;
        for (std::string l; std::getline(f, l);) n++;
        fs::remove(log);
        return n;
    };
    auto good = [&](const Bytes &x) {
        oskaud::Pcm p;
        std::string err;
        const bool ok = oskaud::ffmpeg_decode_xwm(stub.string(), x.data(), x.size(), p, &err);
        if (!ok) std::fprintf(stderr, "decode: %s\n", err.c_str());
        return ok && p.rate == 32000 && p.channels == 1 && p.frames() == kPackets * kFramesPerPacket &&
               !std::memcmp(p.samples.data(), pcm.data(), p.samples.size() * 2);
    };
    CHECK(good(make_xwm(2500))); // a true header: decoded as it is, once
    CHECK(runs() == 1);
    CHECK(good(make_xwm(4000))); // false, and ffmpeg says 0 about the silence it returns
    CHECK(runs() == 2);
    CHECK(good(make_xwm(4000, 77))); // the archive's next file goes straight to the rate found
    CHECK(runs() == 1);
    CHECK(good(make_xwm(24000))); // false, and ffmpeg fails with more messages than a pipe holds
    CHECK(good(make_xwm(0)));
    runs();

    // nothing decodes it: an error that names the file's numbers, not silence
    {
        std::ofstream s(stub);
        s << "#!/bin/sh\ncat > /dev/null\necho 'Invalid data found' >&2\nhead -c 2000 /dev/zero\nexit 0\n";
    }
    Bytes x = make_xwm(6000);
    oskaud::Pcm p;
    std::string err;
    CHECK(!oskaud::ffmpeg_decode_xwm(stub.string(), x.data(), x.size(), p, &err));
    CHECK(err.find("48000 bit/s") != std::string::npos && err.find("Invalid data found") != std::string::npos);
    CHECK(!oskaud::ffmpeg_decode_xwm((tmp / "missing").string(), x.data(), x.size(), p, &err));
#ifndef OSK_QEMU_USER // qemu-user's vfork is a fork, so posix_spawn cannot tell that the program is missing
    CHECK(err.find("cannot run") != std::string::npos);
#endif
}
#endif

int main() {
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path() / ("oskc_fuz_" + std::to_string((unsigned long long)(size_t)&g_fail ^ (u64)std::rand()));
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);
    test_fuz();
    test_archives();
    test_languages(tmp);
    test_rates();
#ifndef _WIN32
    test_decode(tmp);
#endif
    fs::remove_all(tmp, ec);
    if (g_fail) return 1;
    std::printf("oskc audio fuz: ok\n");
    return 0;
}
