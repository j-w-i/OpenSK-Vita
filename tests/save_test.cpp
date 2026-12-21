// Save system + menus host tests (owner U1).
//  - format: writer/parser round trip, chunk lookup, overflow, header/chunk/payload corruption and truncation rejected
//  - files: atomic write (temp + rename), .bak fallback when the main file is corrupt
//  - worker: write/scan/latest/read/delete on its thread, busy rejection
//  - ui: title/pause/save/load/settings navigation events, drawing every screen within the debug-text budget,
//        settings image round trip, string sanitising
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "asset_test_util.h"

extern "C" {
#include "game/blessings.h"
#include "game/crime.h"
#include "game/favorites.h"
#include "game/mount.h"
#include "game/skills.h"
#include "game/stats.h"
#include "platform/thread.h"
#include "save/save.h"
#include "ui/ui.h"
}

static std::vector<u8> make_image(u32 payload_bytes, u32 *size_out) {
    std::vector<u8> buf(payload_bytes + 4096);
    OskSaveWriter w;
    osk_save_writer_init(&w, buf.data(), (u32)buf.size());
    const char hello[] = "hello";
    osk_save_put(&w, OSK_FOURCC('T', 'E', 'S', 'T'), 3, hello, 5); // odd size: padded
    u32 room = 0;
    u8 *p = osk_save_begin(&w, OSK_FOURCC('B', 'I', 'G', ' '), 1, &room);
    CHECK(p && room >= payload_bytes);
    for (u32 i = 0; i < payload_bytes; i++) p[i] = (u8)(i * 7 + 1);
    osk_save_end(&w, payload_bytes);
    OskSaveMeta m{};
    m.label = "UNIT, TEST";
    m.playtime_ms = 123456;
    m.world_form = 0x3C;
    m.pos[0] = 1.f, m.pos[1] = 2.f, m.pos[2] = 3.f;
    m.game_hour = 13.5f;
    m.game_day = 4;
    m.save_index = 9;
    u32 n = osk_save_finish(&w, &m);
    CHECK(n > 0);
    buf.resize(n);
    *size_out = n;
    return buf;
}

static OskSaveHeader meta_header(const char *label, const char *name, u32 level) {
    std::vector<u8> buf(4096);
    OskSaveWriter w;
    osk_save_writer_init(&w, buf.data(), (u32)buf.size());
    OskSaveMeta m{};
    m.label = label;
    m.name = name;
    m.level = level;
    m.race = 0x13746u;
    CHECK(osk_save_finish(&w, &m) > 0);
    OskSaveHeader h;
    std::memcpy(&h, buf.data(), sizeof h);
    CHECK_EQ(osk_save_check_header(&h, sizeof h), OSK_OK);
    return h;
}
static void header_meta_tests() {
    OskSaveHeader h = meta_header("Riverwood", "Lydia", 12);
    CHECK(!std::strcmp(h.label, "Riverwood"));
    CHECK(!std::strcmp(osk_save_name(&h), "Lydia"));
    CHECK_EQ(osk_save_level(&h), 12u);
    CHECK_EQ(osk_save_race(&h), 0x13746u);
    CHECK(!(h.flags & OSK_SAVEF_PACKED_LABEL));
    // a name over 15 characters is packed after the place
    h = meta_header("Whiterun", "Dovahkiin of the North", 300);
    CHECK(h.flags & OSK_SAVEF_PACKED_LABEL);
    CHECK(!std::strcmp(h.label, "Whiterun"));
    CHECK(!std::strcmp(osk_save_name(&h), "Dovahkiin of the North"));
    CHECK_EQ(osk_save_level(&h), 300u); // the full level (flags keep 255 for older readers)
    CHECK_EQ((h.flags >> 8) & 255u, 255u);
    // both long: the place gives way, the name survives (31 characters at most)
    h = meta_header("Bleak Falls Barrow, Sanctum Antechamber", "Abcdefghijklmnopqrstuvwxyz0123456789", 5);
    CHECK(h.flags & OSK_SAVEF_PACKED_LABEL);
    CHECK_EQ(std::strlen(osk_save_name(&h)), 31u);
    CHECK(std::strlen(h.label) + 1 + 31 + 1 <= sizeof h.label);
    // an older header: level in flags only, name at byte 32
    h = meta_header("Helgen", "Ralof", 7);
    h.reserved = 0;
    CHECK_EQ(osk_save_level(&h), 7u);
}

static void format_tests() {
    u32 n = 0;
    std::vector<u8> img = make_image(1000, &n);
    OskSaveImage im;
    CHECK_EQ(osk_save_parse(img.data(), n, &im), OSK_OK);
    CHECK_EQ(im.hdr->chunk_count, 2);
    CHECK_EQ(im.hdr->playtime_ms, 123456);
    CHECK_EQ(im.hdr->save_index, 9);
    CHECK(std::strcmp(im.hdr->label, "UNIT, TEST") == 0);
    CHECK_EQ(n % 4, 0);
    u32 sz = 0, ver = 0;
    const u8 *t = (const u8 *)osk_save_find(&im, OSK_FOURCC('T', 'E', 'S', 'T'), &sz, &ver);
    CHECK(t && sz == 5 && ver == 3 && std::memcmp(t, "hello", 5) == 0);
    const u8 *b = (const u8 *)osk_save_find(&im, OSK_FOURCC('B', 'I', 'G', ' '), &sz, nullptr);
    CHECK(b && sz == 1000 && b[999] == (u8)(999 * 7 + 1));
    CHECK(osk_save_find(&im, OSK_FOURCC('N', 'O', 'P', 'E'), nullptr, nullptr) == nullptr);
    CHECK_EQ(osk_crc32(0, "123456789", 9), 0xCBF43926u); // standard check value

    // every single-byte flip is detected (header CRC, chunk header + payload CRCs, zero padding)
    int undetected = 0;
    for (u32 i = 0; i < n; i++) {
        std::vector<u8> c = img;
        c[i] ^= 0x40;
        OskSaveImage ci;
        if (osk_save_parse(c.data(), n, &ci) == OSK_OK) undetected++;
    }
    CHECK_EQ(undetected, 0);
    // truncation
    for (u32 cut : {0u, 10u, 127u, 128u, 200u, n - 4, n - 1}) {
        OskSaveImage ci;
        CHECK(osk_save_parse(img.data(), cut, &ci) != OSK_OK);
    }
    // overflow: buffer too small -> finish returns 0
    std::vector<u8> small(300);
    OskSaveWriter w;
    osk_save_writer_init(&w, small.data(), (u32)small.size());
    std::vector<u8> big(400, 1);
    osk_save_put(&w, OSK_FOURCC('B', 'I', 'G', ' '), 1, big.data(), (u32)big.size());
    CHECK_EQ(osk_save_finish(&w, nullptr), 0);
    // unsupported version
    std::vector<u8> v = img;
    OskSaveHeader h;
    std::memcpy(&h, v.data(), sizeof h);
    h.version = 99;
    h.header_crc = 0;
    h.header_crc = osk_crc32(0, &h, sizeof h);
    std::memcpy(v.data(), &h, sizeof h);
    CHECK_EQ(osk_save_parse(v.data(), n, &im), OSK_ERR_UNSUPPORTED);
}

static void file_tests(const std::string &dir) {
    u32 n = 0;
    std::vector<u8> img = make_image(5000, &n);
    std::string path = dir + "file.oss";
    CHECK_EQ(osk_save_write_file(path.c_str(), img.data(), n), OSK_OK);
    struct stat st;
    CHECK(stat((path + ".tmp").c_str(), &st) != 0); // temp renamed away
    std::vector<u8> rd(1 << 20);
    CHECK_EQ(osk_save_read_file(path.c_str(), rd.data(), (u32)rd.size()), (long long)n);
    CHECK(std::memcmp(rd.data(), img.data(), n) == 0);
    OskSaveHeader h;
    CHECK_EQ(osk_save_read_header(path.c_str(), &h), OSK_OK);
    CHECK_EQ(h.file_size, n);
    // too small a buffer
    CHECK_EQ(osk_save_read_file(path.c_str(), rd.data(), 100), OSK_ERR_NOMEM);
    // corrupt main file + good .bak (crash between the Vita renames) -> recovered
    std::vector<u8> bad = img;
    bad[n - 10] ^= 1;
    CHECK_EQ(osk_savefs_write((path + ".bak").c_str(), img.data(), n), OSK_OK);
    CHECK_EQ(osk_savefs_write(path.c_str(), bad.data(), n), OSK_OK);
    CHECK_EQ(osk_save_read_file(path.c_str(), rd.data(), (u32)rd.size()), (long long)n);
    // corrupt main, no .bak -> rejected
    osk_savefs_remove((path + ".bak").c_str());
    CHECK_EQ(osk_save_read_file(path.c_str(), rd.data(), (u32)rd.size()), OSK_ERR_FORMAT);
    // torn file (shorter than file_size) -> header check fails too
    CHECK_EQ(osk_savefs_write(path.c_str(), img.data(), n / 2), OSK_OK);
    CHECK(osk_save_read_header(path.c_str(), &h) != OSK_OK);
    CHECK_EQ(osk_save_remove_file(path.c_str()), OSK_OK);
    CHECK(stat(path.c_str(), &st) != 0);
    CHECK_EQ(osk_save_read_file(path.c_str(), rd.data(), (u32)rd.size()), OSK_ERR_NOT_FOUND);
}

// The Vita's replace (its rename cannot replace a file), with the power going before every one of its steps: whatever is
// left, a whole save reads back: the new one, or the one that was there.
static int g_steps_left, g_steps;
static int step_ok() { g_steps++; return g_steps_left-- > 0; }
static int fs_exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
static OskResult fs_rename(const char *a, const char *b) {
    CHECK(!fs_exists(b)); // the Vita refuses this
    return step_ok() && std::rename(a, b) == 0 ? OSK_OK : OSK_ERR_IO;
}
static OskResult fs_remove(const char *p) { return step_ok() ? osk_savefs_remove(p) : OSK_ERR_IO; }

static void set_index(std::vector<u8> &img, u32 index) {
    OskSaveHeader h;
    std::memcpy(&h, img.data(), sizeof h);
    h.save_index = index;
    h.header_crc = 0;
    h.header_crc = osk_crc32(0, &h, sizeof h);
    std::memcpy(img.data(), &h, sizeof h);
}
static u32 read_index(const std::string &path, std::vector<u8> &rd) { // 0: nothing to load
    OskSaveHeader h, listed;
    if (osk_save_read_file(path.c_str(), rd.data(), (u32)rd.size()) < 0) return 0;
    std::memcpy(&h, rd.data(), sizeof h);
    CHECK_EQ(osk_save_read_header(path.c_str(), &listed), OSK_OK); // what loads is in the list too
    return h.save_index;
}

static void power_loss_tests(const std::string &dir) {
    static const OskSaveFsOps ops = {fs_exists, fs_rename, fs_remove};
    const std::string path = dir + "power.oss", tmp = path + ".tmp", bak = path + ".bak";
    u32 n = 0;
    std::vector<u8> oldi = make_image(3000, &n), newi = oldi, rd(1 << 20);
    set_index(oldi, 1), set_index(newi, 2);
    std::vector<u8> torn(oldi.begin(), oldi.begin() + n / 2);
    // main file: whole / cut off / missing, .bak beside it: none / whole
    for (int main_state = 0; main_state < 3; main_state++)
        for (int has_bak = 0; has_bak < 2; has_bak++)
            for (int cut = 0; cut < 8; cut++) {
                osk_save_remove_file(path.c_str());
                if (main_state == 0) osk_savefs_write(path.c_str(), oldi.data(), n);
                if (main_state == 1) osk_savefs_write(path.c_str(), torn.data(), (u32)torn.size());
                if (has_bak) osk_savefs_write(bak.c_str(), oldi.data(), n);
                osk_savefs_write(tmp.c_str(), newi.data(), n);
                g_steps_left = cut, g_steps = 0;
                const OskResult r = osk_save_replace_steps(&ops, tmp.c_str(), path.c_str());
                const u32 got = read_index(path, rd);
                CHECK(got == 1 || got == 2);
                if (cut >= g_steps) CHECK(r == OSK_OK && got == 2 && !fs_exists(tmp.c_str()) && !fs_exists(bak.c_str()));
                // the next save goes through, whatever was left
                g_steps_left = 100;
                osk_savefs_write(tmp.c_str(), newi.data(), n);
                CHECK_EQ(osk_save_replace_steps(&ops, tmp.c_str(), path.c_str()), OSK_OK);
                CHECK_EQ(read_index(path, rd), 2u);
            }
    // cut off in the middle of writing .tmp: the old one is still the save
    for (u32 at = 0; at < n; at += 97) {
        osk_savefs_write(path.c_str(), oldi.data(), n);
        osk_savefs_write(tmp.c_str(), newi.data(), at);
        CHECK_EQ(read_index(path, rd), 1u);
    }
    // the storage takes nothing (a directory in the way): the old one stays
    osk_save_remove_file(path.c_str());
    osk_savefs_write(path.c_str(), oldi.data(), n);
    mkdir(tmp.c_str(), 0755);
    CHECK(osk_save_write_file(path.c_str(), newi.data(), n) != OSK_OK);
    CHECK_EQ(read_index(path, rd), 1u);
    rmdir(tmp.c_str());
    // from a newer build: refused, not half understood
    OskSaveHeader h;
    std::memcpy(&h, newi.data(), sizeof h);
    CHECK_EQ(h.flags >> 24, OSK_SAVE_REVISION);
    h.flags = (h.flags & 0xFFFFFFu) | (OSK_SAVE_REVISION + 1u) << 24;
    h.header_crc = 0;
    h.header_crc = osk_crc32(0, &h, sizeof h);
    std::memcpy(newi.data(), &h, sizeof h);
    OskSaveImage im;
    CHECK_EQ(osk_save_parse(newi.data(), n, &im), OSK_ERR_UNSUPPORTED);
    osk_save_remove_file(path.c_str());
}

static OskSaveIoResult wait_io() {
    OskSaveIoResult r{};
    for (int i = 0; i < 20000 && !osk_save_io_poll(&r); i++) osk_thread_sleep_us(100);
    return r;
}

static void worker_tests(const std::string &dir) {
    CHECK_EQ(osk_save_io_init(dir.c_str(), 1 << 20), OSK_OK);
    CHECK_EQ(osk_save_io_scan(), OSK_OK);
    OskSaveIoResult r = wait_io();
    CHECK_EQ(r.op, OSK_SAVE_OP_SCAN);
    CHECK_EQ(osk_save_io_latest(), -1);
    u32 n = 0;
    std::vector<u8> img = make_image(20000, &n);
    for (int slot = 0; slot < OSK_SAVE_SLOTS; slot++) {
        OskSaveHeader h;
        std::memcpy(&h, img.data(), sizeof h);
        h.save_index = (u32)(10 + (slot == 2 ? 50 : slot)); // slot 2 newest
        h.header_crc = 0;
        h.header_crc = osk_crc32(0, &h, sizeof h);
        std::memcpy(img.data(), &h, sizeof h);
        CHECK_EQ(osk_save_io_write(slot, img.data(), n), OSK_OK);
        CHECK_EQ(osk_save_io_write(slot, img.data(), n), OSK_ERR_BUSY); // one job at a time
        r = wait_io();
        CHECK_EQ(r.op, OSK_SAVE_OP_WRITE);
        CHECK_EQ(r.result, OSK_OK);
        CHECK_EQ(r.size, n);
    }
    for (int slot = 0; slot < OSK_SAVE_SLOTS; slot++) CHECK(osk_save_io_slot(slot)->valid);
    CHECK_EQ(osk_save_io_latest(), 2);
    CHECK_EQ(osk_save_io_read(2), OSK_OK);
    r = wait_io();
    CHECK_EQ(r.op, OSK_SAVE_OP_READ);
    CHECK_EQ(r.result, OSK_OK);
    CHECK(r.data && r.size == n);
    // Regression: submitting a new READ after polling must NOT overwrite the previous poll's r.data buffer
    std::vector<u8> snap((const u8 *)r.data, (const u8 *)r.data + r.size);
    CHECK_EQ(osk_save_io_read(0), OSK_OK);
    for (int i = 0; i < 50 && osk_save_io_busy(); i++) osk_thread_sleep_us(100);
    CHECK(std::memcmp(r.data, snap.data(), snap.size()) == 0);
    OskSaveIoResult r_next = wait_io();
    CHECK_EQ(r_next.op, OSK_SAVE_OP_READ);
    CHECK_EQ(r_next.result, OSK_OK);
    // The player died: the newest save, then the next older one while they cannot be loaded, then the title screen, once
    {
        OskSaveReload rl{};
        int slot = -1;
        CHECK_EQ(osk_save_reload_tick(&rl, 0, &slot), OSK_RELOAD_NOTHING); // alive
        std::vector<int> order;
        OskReloadStep st = OSK_RELOAD_NOTHING;
        for (int i = 0; i < 2 * OSK_SAVE_SLOTS + 4 && st != OSK_RELOAD_NONE_LEFT; i++) {
            st = osk_save_reload_tick(&rl, 1, &slot);
            if (st != OSK_RELOAD_READING) continue;
            order.push_back(slot);
            CHECK_EQ(osk_save_reload_tick(&rl, 1, &slot), OSK_RELOAD_NOTHING); // one at a time
            r = wait_io();
            CHECK(r.op == OSK_SAVE_OP_READ && r.slot == order.back());
            CHECK_EQ(osk_save_reload_tick(&rl, 1, &slot), OSK_RELOAD_NOTHING); // until the caller says it was no good
            osk_save_reload_failed(&rl);
        }
        CHECK_EQ(st, OSK_RELOAD_NONE_LEFT);
        CHECK_EQ((int)order.size(), OSK_SAVE_SLOTS);
        CHECK_EQ(order[0], 2);
        for (size_t i = 1; i < order.size(); i++) CHECK(osk_save_io_slot(order[i])->hdr.save_index < osk_save_io_slot(order[i - 1])->hdr.save_index);
        CHECK_EQ(osk_save_reload_tick(&rl, 1, &slot), OSK_RELOAD_NOTHING);
        osk_save_reload_tick(&rl, 0, &slot); // loaded by hand, alive: the next death begins with the newest again
        CHECK_EQ(osk_save_reload_tick(&rl, 1, &slot), OSK_RELOAD_READING);
        CHECK_EQ(slot, 2);
        wait_io();
    }
    // corrupt payload in slot 1 on disk -> the scan reads headers only (still listed), the read rejects it
    std::string p1 = dir + "slot1.oss";
    std::vector<u8> bad = img;
    bad[sizeof(OskSaveHeader) + 40] ^= 0xFF;
    CHECK_EQ(osk_savefs_write(p1.c_str(), bad.data(), n), OSK_OK);
    CHECK_EQ(osk_save_io_scan(), OSK_OK);
    wait_io();
    CHECK(osk_save_io_slot(1)->valid && !osk_save_io_slot(1)->corrupt);
    CHECK_EQ(osk_save_io_read(1), OSK_OK);
    r = wait_io();
    CHECK_EQ(r.result, OSK_ERR_FORMAT);
    // corrupt header -> the scan flags it
    bad = img;
    bad[20] ^= 0xFF;
    CHECK_EQ(osk_savefs_write(p1.c_str(), bad.data(), n), OSK_OK);
    CHECK_EQ(osk_save_io_scan(), OSK_OK);
    wait_io();
    CHECK(osk_save_io_slot(1)->corrupt && !osk_save_io_slot(1)->valid);
    // truncated file (header claims more) -> flagged too
    CHECK_EQ(osk_savefs_write(p1.c_str(), img.data(), n - 4), OSK_OK);
    CHECK_EQ(osk_save_io_scan(), OSK_OK);
    wait_io();
    CHECK(osk_save_io_slot(1)->corrupt && !osk_save_io_slot(1)->valid);
    // settings file slot is not listed by scans
    CHECK_EQ(osk_save_io_write(OSK_SAVE_SLOT_SETTINGS, img.data(), n), OSK_OK);
    wait_io();
    struct stat st;
    CHECK(stat((dir + "settings.oss").c_str(), &st) == 0);
    for (int slot = 0; slot <= OSK_SAVE_SLOT_SETTINGS; slot++) {
        CHECK_EQ(osk_save_io_delete(slot), OSK_OK);
        wait_io();
    }
    CHECK_EQ(osk_save_io_latest(), -1);
    CHECK(stat(p1.c_str(), &st) != 0);
    osk_save_io_shutdown();
}

// ---- ui ----
struct Rec {
    std::vector<std::string> lines;
    u32 quads = 0; // gfx debug text cost: 1 backing quad per call + 1 per visible glyph
};
static void rec_text(void *user, int x, int y, u32 rgba, const char *s) {
    Rec *r = (Rec *)user;
    (void)rgba;
    CHECK(x >= -12 && x < 960 && y >= -18 && y < 544);
    CHECK(std::strlen(s) <= 96);
    r->lines.push_back(s);
    r->quads += 1;
    for (const char *c = s; *c; c++) r->quads += *c != ' ';
}
static bool drew(const Rec &r, const char *needle) {
    for (auto &l : r.lines)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}
static OskUiEvent press(u32 b, const OskUiContext &c) {
    OskInput in{};
    in.pressed = b;
    in.buttons = b;
    OskUiEvent e = osk_ui_update(&in, &c, 1.f / 30.f);
    OskInput up{};
    osk_ui_update(&up, &c, 1.f / 30.f); // release (resets auto repeat)
    return e;
}

static void ui_tests(const std::string &dir) {
    CHECK_EQ(osk_save_io_init(dir.c_str(), 1 << 20), OSK_OK);
    osk_ui_init();
    OskUiContext c{};
    c.player_pos[0] = 21600.f, c.player_pos[1] = -45600.f;
    c.world_form = 0x3C;
    c.hour = 14.25f;
    c.playtime_ms = 3723000;
    OskUiDraw d{rec_text, nullptr};
    // title without saves: CONTINUE disabled, NEW GAME selected
    osk_ui_open(OSK_UI_TITLE);
    wait_io();
    CHECK_EQ(osk_ui_screen(), OSK_UI_TITLE);
    Rec r;
    d.user = &r;
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "NO SAVED GAMES") && drew(r, "> NEW GAME"));
    CHECK(r.quads < 1536);
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_NEW_GAME);
    // pause -> save slot 1 (empty: immediate), then overwrite needs a second press
    osk_ui_open(OSK_UI_PAUSE);
    CHECK(osk_ui_active());
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "PAUSED") && drew(r, "DAY 1 14:15") && drew(r, "1H 02M"));
    press(OSK_BTN_DOWN, c);
    press(OSK_BTN_DOWN, c);
    press(OSK_BTN_CROSS, c);
    CHECK_EQ(osk_ui_screen(), OSK_UI_SAVE);
    wait_io(); // scan started by entering the screen
    OskUiEvent e = press(OSK_BTN_CROSS, c);
    CHECK_EQ(e.action, OSK_UI_ACT_SAVE);
    CHECK_EQ(e.slot, 1);
    u32 n = 0;
    std::vector<u8> img = make_image(100, &n);
    CHECK_EQ(osk_save_io_write(1, img.data(), n), OSK_OK);
    wait_io();
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "SLOT 1") && drew(r, "UNIT. TEST")); // label sanitised (no ',' glyph)
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_NONE); // occupied: confirm first
    r = Rec();
    osk_ui_draw(&d, &c);
    CHECK(drew(r, "OVERWRITE?"));
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_SAVE);
    // back to pause, load screen: quick (empty) then slot 1
    press(OSK_BTN_CIRCLE, c);
    CHECK_EQ(osk_ui_screen(), OSK_UI_PAUSE);
    press(OSK_BTN_DOWN, c); // LOAD GAME
    press(OSK_BTN_CROSS, c);
    CHECK_EQ(osk_ui_screen(), OSK_UI_LOAD);
    wait_io();
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_NONE); // quick slot empty
    press(OSK_BTN_DOWN, c);
    e = press(OSK_BTN_CROSS, c);
    CHECK_EQ(e.action, OSK_UI_ACT_LOAD);
    CHECK_EQ(e.slot, 1);
    // journal / map without records: draw placeholders; settings change + persistence image
    press(OSK_BTN_CIRCLE, c);
    for (OskUiScreen s : {OSK_UI_JOURNAL, OSK_UI_MAP, OSK_UI_SETTINGS, OSK_UI_CONFIRM_QUIT}) {
        osk_ui_open(OSK_UI_PAUSE);
        osk_ui_open(s);
        r = Rec();
        osk_ui_draw(&d, &c);
        CHECK(!r.lines.empty());
        CHECK(r.quads < 1536);
    }
    osk_ui_open(OSK_UI_PAUSE);
    osk_ui_open(OSK_UI_SETTINGS);
    f32 ts0 = osk_ui_settings()->timescale;
    CHECK_EQ(press(OSK_BTN_RIGHT, c).action, OSK_UI_ACT_OPTIONS_CHANGED);
    CHECK(osk_ui_settings()->timescale > ts0);
    press(OSK_BTN_DOWN, c);
    press(OSK_BTN_DOWN, c);
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_OPTIONS_CHANGED); // invert Y on
    CHECK_EQ(osk_ui_settings()->invert_y, 1);
    std::vector<u8> sb(4096);
    u32 sn = osk_ui_settings_image(sb.data(), (u32)sb.size());
    CHECK(sn > 0);
    OskUiSettings saved = *osk_ui_settings();
    osk_ui_init(); // defaults
    CHECK_EQ(osk_ui_settings()->invert_y, 0);
    CHECK_EQ(osk_ui_settings_from_image(sb.data(), sn), 1);
    CHECK(std::memcmp(osk_ui_settings(), &saved, sizeof saved) == 0);
    sb[sn - 3] ^= 1;
    CHECK_EQ(osk_ui_settings_from_image(sb.data(), sn), 0);
    // quit to title
    osk_ui_open(OSK_UI_PAUSE);
    osk_ui_open(OSK_UI_CONFIRM_QUIT);
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_NONE); // "NO" -> back to pause
    CHECK_EQ(osk_ui_screen(), OSK_UI_PAUSE);
    osk_ui_open(OSK_UI_CONFIRM_QUIT);
    press(OSK_BTN_DOWN, c);
    CHECK_EQ(press(OSK_BTN_CROSS, c).action, OSK_UI_ACT_QUIT_TITLE);
    CHECK_EQ(osk_ui_screen(), OSK_UI_TITLE);
    // START resumes from any in-game menu
    osk_ui_open(OSK_UI_PAUSE);
    osk_ui_open(OSK_UI_MAP);
    CHECK_EQ(press(OSK_BTN_START, c).action, OSK_UI_ACT_RESUME);
    CHECK(!osk_ui_active());
    char s[32];
    osk_ui_sanitize(s, sizeof s, "Dragon's Reach, Whiterun;");
    CHECK(std::strcmp(s, "Dragon`s Reach. Whiterun:") == 0);
    osk_save_io_delete(1);
    wait_io();
    osk_save_io_shutdown();
}

// Everything the game libraries save, as the app writes it: save, forget it all, load, save again -> the same bytes.
struct State {
    OskBlessings bless;
    OskCrimeSys crime;
    OskMountState mount;
    OskPlayerSkills skills;
};
static void state_reset(State &s) {
    osk_blessings_init(&s.bless);
    osk_crime_init(&s.crime);
    osk_mount_init(&s.mount);
    osk_skills_init(&s.skills);
    osk_stats_reset();
    osk_favorites_load(nullptr, 0);
}
static std::vector<u8> state_save(const State &s) {
    std::vector<u8> buf(256u << 10);
    OskSaveWriter w;
    osk_save_writer_init(&w, buf.data(), (u32)buf.size());
    OskBlessingsSave b;
    osk_blessings_save_fill(&s.bless, &b);
    osk_save_put(&w, OSK_SAVE_CHUNK_BLESS, OSK_BLESSINGS_SAVE_VERSION, &b, sizeof b);
    OskCrimeSave c;
    osk_crime_save_fill(&s.crime, &c);
    osk_save_put(&w, OSK_SAVE_CHUNK_CRIME, OSK_CRIME_SAVE_VERSION, &c, sizeof c);
    OskMountSave m;
    osk_mount_save_fill(&s.mount, &m);
    osk_save_put(&w, OSK_SAVE_CHUNK_MOUNT, OSK_MOUNT_SAVE_VERSION, &m, sizeof m);
    OskSkillsSave k;
    osk_skills_save_fill(&s.skills, &k);
    osk_save_put(&w, OSK_SKILLS_SAVE_CHUNK, OSK_SKILLS_SAVE_VERSION, &k, sizeof k);
    u32 pb[1u + OSK_SKILLS_MAX_PERKS + OSK_SKILL_COUNT];
    osk_save_put(&w, OSK_SKILLS_PERK_CHUNK, OSK_SKILLS_PERK_VERSION, pb, osk_skills_perks_save_fill(&s.skills, pb, (u32)(sizeof pb / 4)));
    u32 n;
    const s32 *st = osk_stats_data(&n);
    osk_save_put(&w, OSK_STATS_CHUNK, 1, st, n);
    u32 fav[OSK_FAVORITES_MAX];
    n = osk_favorites_save(fav, sizeof fav);
    osk_save_put(&w, OSK_SAVE_CHUNK_FAVORITES, 1, fav, n);
    OskSaveMeta meta{};
    meta.label = "state";
    n = osk_save_finish(&w, &meta);
    CHECK(n > 0);
    buf.resize(n);
    return buf;
}
static void state_load(State &s, const std::vector<u8> &buf) {
    OskSaveImage img;
    u32 n = 0;
    const void *p;
    CHECK_EQ(osk_save_parse(buf.data(), (u32)buf.size(), &img), OSK_OK);
    CHECK((p = osk_save_find(&img, OSK_SAVE_CHUNK_BLESS, &n, nullptr)) && osk_blessings_save_apply(&s.bless, p, n));
    CHECK((p = osk_save_find(&img, OSK_SAVE_CHUNK_CRIME, &n, nullptr)) && osk_crime_save_apply(&s.crime, p, n));
    CHECK((p = osk_save_find(&img, OSK_SAVE_CHUNK_MOUNT, &n, nullptr)) && osk_mount_save_apply(&s.mount, p, n));
    CHECK((p = osk_save_find(&img, OSK_SKILLS_SAVE_CHUNK, &n, nullptr)) && osk_skills_save_apply(&s.skills, p, n));
    CHECK((p = osk_save_find(&img, OSK_SKILLS_PERK_CHUNK, &n, nullptr)) && osk_skills_perks_save_apply(&s.skills, p, n));
    CHECK((p = osk_save_find(&img, OSK_STATS_CHUNK, &n, nullptr)) != nullptr);
    osk_stats_load(p, n);
    CHECK((p = osk_save_find(&img, OSK_SAVE_CHUNK_FAVORITES, &n, nullptr)) != nullptr);
    osk_favorites_load(p, n);
}

static void state_tests() {
    static State a, b;
    state_reset(a);
    // a werewolf with a stone, a blessing, a disease and rest
    a.bless.active_stone = 3, a.bless.crown_stone = 5, a.bless.aetherial_crown_equipped = 1;
    a.bless.active_shrine = 2, a.bless.shrine_time_left_s = 1234.5f;
    a.bless.disease_mask = 2u, a.bless.is_werewolf = 1, a.bless.beast_form_active = 1, a.bless.beast_form_time_left_s = 77.f;
    a.bless.rested_tier = OSK_SKILL_WELL_RESTED, a.bless.rested_hours_left = 6.25f;
    a.bless.stones_discovered_mask = 0x1F, a.bless.wolf_perks = 1, a.bless.wolf_points = 2, a.bless.wolf_earned = 3;
    a.bless.custom_count = 1, a.bless.custom[0].spell_form = 0x1234u, a.bless.custom[0].hours = 9.f;
    a.bless.werewolf_days = 8, a.bless.affliction_hours = 3.f;
    // wanted in two holds, a guild member, things kept by one jail, sitting in the cell of another
    const OskConfiscatedItem mine[] = {{0x12EB7u, 1, 25, 0, {0}}, {OSK_LOCKPICK_FORM_ID, 7, 2, 0, {0}}, {0x64B33u, 3, 500, 1, {0}}};
    osk_crime_set_thieves_guild(&a.crime, 1, 1, (1u << OSK_HOLD_RIFT) | 1u);
    osk_crime_set_thane(&a.crime, OSK_HOLD_REACH, 1);
    CHECK(osk_crime_report(&a.crime, OSK_HOLD_EASTMARCH, OSK_CRIME_MURDER, 0, 0x4001u) >= 0);
    CHECK(osk_crime_report(&a.crime, OSK_HOLD_RIFT, OSK_CRIME_ASSAULT, 0, 0x4002u) >= 0);
    CHECK(osk_crime_enter_jail(&a.crime, OSK_HOLD_RIFT, mine, 3, nullptr));
    CHECK(osk_crime_escape_jail(&a.crime, 1, 0));
    CHECK(osk_crime_enter_jail(&a.crime, OSK_HOLD_EASTMARCH, mine, 3, nullptr));
    // riding somebody else's horse; their own waits elsewhere
    const f32 stable[3] = {10.f, 20.f, 30.f}, here[3] = {4000.f, -5000.f, 60.f}, saddle[3] = {4000.f, -5000.f, 92.f};
    osk_mount_set_owned_horse(&a.mount, 0x68D73u, stable, 1.f);
    CHECK(osk_mount_enter(&a.mount, 0x55555u, here, 2.f));
    a.mount.stamina = 33.f, a.mount.stamina_exhausted = 1;
    // skills
    u8 boost[OSK_SKILL_COUNT] = {10, 5};
    osk_skills_new_character(&a.skills, 0x13746u, boost);
    osk_skills_increment(&a.skills, 0, 12);
    CHECK(osk_skills_level_up(&a.skills, 2));
    osk_skills_use(&a.skills, 7, 20.f);
    osk_skills_mod(&a.skills, 9, -3.5f);
    osk_skills_set_xp_mult(&a.skills, 4, 1.5f);
    a.skills.trained = 4, a.skills.dragon_souls = 6, a.skills.legendary[17] = 2;
    for (u32 i = 0; i < OSK_SKILLS_MAX_PERKS; i++) CHECK(osk_skills_add_perk(&a.skills, 0xBABE0u + i));
    for (u32 i = 0; i < OSK_FAVORITES_MAX; i++) osk_favorite_toggle(0x9000u + i);
    const char *stat = nullptr;
    s32 v = 0;
    u32 stats = 0;
    for (; osk_stat_at(stats, &stat, &v) >= 0; stats++) osk_stat_add(stat, (s32)(stats + 1));
    CHECK(stats > 40);
    for (int i = 0; i < 3; i++) osk_stat_used(OSK_STAT_FAV_SHOUT, 0x13E22u);

    const std::vector<u8> one = state_save(a);
    state_reset(b);
    CHECK(state_save(b) != one);
    state_load(b, one);
    const std::vector<u8> two = state_save(b);
    CHECK(one.size() == two.size() && std::memcmp(one.data() + sizeof(OskSaveHeader), two.data() + sizeof(OskSaveHeader), one.size() - sizeof(OskSaveHeader)) == 0);

    CHECK(b.bless.active_stone == 3 && b.bless.beast_form_active && b.bless.custom[0].spell_form == 0x1234u);
    CHECK(b.crime.tg_member && b.crime.tg_guildmaster && b.crime.tg_influence_mask == a.crime.tg_influence_mask && b.crime.jail_escapes == 1);
    CHECK(osk_crime_bribe_cost(&b.crime, OSK_HOLD_EASTMARCH, 20.f, 1) == osk_crime_bribe_cost(&a.crime, OSK_HOLD_EASTMARCH, 20.f, 1));
    CHECK(osk_crime_chest_count(&b.crime, OSK_HOLD_RIFT, 1) == 1 && osk_crime_chest_count(&b.crime, OSK_HOLD_RIFT, 0) == 2);
    OskConfiscatedItem got[4];
    CHECK(osk_crime_loot_chest(&b.crime, OSK_HOLD_RIFT, 1, got, 4) == 1 && got[0].form_id == 0x64B33u && got[0].count == 3 && got[0].stolen);
    OskHold hold = OSK_HOLD_WHITERUN;
    CHECK(osk_crime_jail_phase(&b.crime, nullptr) == OSK_JAIL_NONE && osk_crime_jail_pending(&b.crime, &hold) && hold == OSK_HOLD_EASTMARCH);
    CHECK(osk_crime_jail_resume(&b.crime) && osk_crime_jail_phase(&b.crime, &hold) == OSK_JAIL_IN_CELL && hold == OSK_HOLD_EASTMARCH);
    CHECK(!osk_crime_jail_resume(&b.crime));
    u32 days = 0, back = 0;
    CHECK(osk_crime_sleep_in_jail_bed(&b.crime, &days, nullptr, got, 4, &back) && days > 0 && back == 2 && got[0].form_id == 0x12EB7u);

    CHECK(!b.mount.active && osk_mount_pending(&b.mount) == 0x55555u && osk_mount_owned_horse(&b.mount) == 0x68D73u);
    State c = b;
    CHECK(!osk_mount_resume(&c.mount, stable) && !osk_mount_pending(&c.mount) && !c.mount.active); // the player walked off
    CHECK(osk_mount_resume(&b.mount, saddle) && b.mount.active && b.mount.horse_ref == 0x55555u);
    CHECK(b.mount.pos[0] == here[0] && b.mount.pos[1] == here[1] && b.mount.stamina == 33.f && b.mount.stamina_exhausted);
    CHECK(b.mount.owned_horse_pos[0] == stable[0] && !osk_mount_pending(&b.mount));

    CHECK(b.skills.dragon_souls == 6 && b.skills.trained == 4 && b.skills.perk_count == OSK_SKILLS_MAX_PERKS && b.skills.legendary[17] == 2);
    CHECK(osk_skills_xp_mult(&b.skills, 4) == osk_skills_xp_mult(&a.skills, 4));
    CHECK(osk_favorite(0x9000u) && osk_favorite(0x9000u + OSK_FAVORITES_MAX - 1));
    for (u32 i = 0; i < stats; i++) CHECK(osk_stat_at(i, &stat, &v) >= 0 && v >= (s32)(i + 1));
    CHECK(osk_stat_favorite(OSK_STAT_FAV_SHOUT, &v) == 0x13E22u && v == 3);

    // a new game after it keeps none of it
    osk_skills_new_character(&b.skills, 0, nullptr);
    CHECK(b.skills.dragon_souls == 0 && b.skills.perk_count == 0);
    // the bounty went away some other way before the cell was found again: no sentence to go back to
    static State d;
    state_reset(d);
    state_load(d, one);
    d.crime.holds[OSK_HOLD_EASTMARCH].bounty = d.crime.holds[OSK_HOLD_EASTMARCH].violent_bounty = 0;
    CHECK(!osk_crime_jail_resume(&d.crime) && osk_crime_jail_phase(&d.crime, nullptr) == OSK_JAIL_NONE);
}

// Chunks of earlier builds load with what they had; damaged ones leave the state alone.
static void old_chunk_tests() {
    static OskCrimeSys c;
    static OskCrimeSave cs;
    osk_crime_init(&c);
    CHECK(osk_crime_report(&c, OSK_HOLD_REACH, OSK_CRIME_ASSAULT, 0, 7u) >= 0);
    osk_crime_set_thieves_guild(&c, 1, 0, 3u);
    osk_crime_save_fill(&c, &cs);
    const u32 bounty = c.holds[OSK_HOLD_REACH].bounty;
    cs.version = 1;
    osk_crime_init(&c);
    CHECK(osk_crime_save_apply(&c, &cs, OSK_CRIME_SAVE_V1) && c.holds[OSK_HOLD_REACH].bounty == bounty && !c.tg_member);
    cs.version = OSK_CRIME_SAVE_VERSION;
    CHECK(!osk_crime_save_apply(&c, &cs, OSK_CRIME_SAVE_V1) && !osk_crime_save_apply(&c, &cs, sizeof cs - 4));
    cs.evidence_count[2] = OSK_CRIME_CHEST_CAP + 1;
    CHECK(!osk_crime_save_apply(&c, &cs, sizeof cs));
    cs.evidence_count[2] = 0, cs.jail_hold = OSK_HOLD_COUNT;
    CHECK(!osk_crime_save_apply(&c, &cs, sizeof cs));
    cs.jail_hold = 0;
    CHECK(osk_crime_save_apply(&c, &cs, sizeof cs) && c.tg_member);

    OskMountState m;
    OskMountSave ms;
    const f32 at[3] = {1.f, 2.f, 3.f};
    osk_mount_init(&m);
    osk_mount_set_owned_horse(&m, 5u, at, 0.5f);
    CHECK(osk_mount_enter(&m, 5u, at, 0.5f));
    osk_mount_save_fill(&m, &ms);
    CHECK_EQ(OSK_MOUNT_SAVE_V1, 24u);
    ms.version = 1;
    osk_mount_init(&m);
    CHECK(osk_mount_save_apply(&m, &ms, OSK_MOUNT_SAVE_V1) && osk_mount_owned_horse(&m) == 5u && !osk_mount_pending(&m));
    ms.version = OSK_MOUNT_SAVE_VERSION;
    CHECK(!osk_mount_save_apply(&m, &ms, OSK_MOUNT_SAVE_V1));
    ms.stamina = ms.max_stamina + 1.f;
    CHECK(!osk_mount_save_apply(&m, &ms, sizeof ms) && !osk_mount_pending(&m));
    // not resumed yet (nothing near to ride): the next save still has it, a fast travel ends it
    ms.stamina = 50.f;
    CHECK(osk_mount_save_apply(&m, &ms, sizeof ms));
    OskMountSave again;
    osk_mount_save_fill(&m, &again);
    CHECK(std::memcmp(&ms, &again, sizeof ms) == 0);
    osk_mount_fast_travel_transfer(&m, at, 0.f);
    CHECK(!osk_mount_pending(&m));

    OskPlayerSkills s;
    OskSkillsSave ks;
    osk_skills_init(&s);
    s.dragon_souls = 9;
    osk_skills_save_fill(&s, &ks);
    ks.version = 3;
    CHECK(osk_skills_save_apply(&s, &ks, 284u) && s.dragon_souls == 0 && s.xp_mult[0] == 1.f); // what beta 0.6 wrote

    const u32 fav[] = {0x10u, 0u, 0x10u, 0x20u};
    const u32 *f;
    osk_favorites_load(fav, sizeof fav);
    CHECK(osk_favorites(&f) == 2);
    osk_favorite_toggle(0x10u);
    CHECK(!osk_favorite(0x10u));
    osk_favorites_load(nullptr, 0);

    // the settings file: the sizes are kept, a file of an earlier build gives the default, nonsense is put right
    const OskUiSettings keep = *osk_ui_settings();
    std::vector<u8> img(4096);
    osk_ui_set_dialogue_font_scale(1.45f);
    osk_ui_settings()->difficulty = 4, osk_ui_settings()->voice_volume = 0.25f;
    const u32 n = osk_ui_settings_image(img.data(), (u32)img.size());
    CHECK(n > 0);
    osk_ui_set_dialogue_font_scale(1.f);
    osk_ui_settings()->difficulty = 0, osk_ui_settings()->voice_volume = 1.f;
    CHECK(osk_ui_settings_from_image(img.data(), n));
    CHECK(osk_ui_dialogue_font_scale() == 1.45f && osk_ui_settings()->difficulty == 4 && osk_ui_settings()->voice_volume == 0.25f);
    *osk_ui_settings() = keep;
}

int main() {
    std::string dir = test_tmp_path("saves/");
    mkdir(dir.c_str(), 0755);
    format_tests();
    header_meta_tests();
    file_tests(dir);
    power_loss_tests(dir);
    worker_tests(dir);
    ui_tests(dir);
    state_tests();
    old_chunk_tests();
    rmdir(dir.c_str());
    std::printf("save_test: %s (%d failures)\n", g_failures ? "FAILED" : "OK", g_failures);
    return g_failures ? 1 : 0;
}
