// Scenario 69: books have their text. Each is opened, looked at and turned to its end, and the letters that are drawn on its pages are
// counted; also when memory or the card is away for a moment as it opens. IG_BOOKS=FILE: these forms, one a line, instead of the few.
#include "ingame_harness.h"
#include <fstream>

namespace {
struct Sheets { bool up = false; int want = 0, drawn = 0, first = 0, spreads = 0, empty = 0; u32 lost = 0; };
// letters in a text: no tags, no spaces, a picture is one
int letters(const std::string &t) {
    int n = 0;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == '<') { i = t.find('>', i); if (i == std::string::npos) break; continue; }
        if (!t.compare(i, 11, "[pagebreak]")) { i += 10; continue; }
        if (!t.compare(i, 2, "\xC2\xA0")) { i++; continue; }
        n += (unsigned char)t[i] > ' ' && ((unsigned char)t[i] & 0xC0u) != 0x80u;
    }
    return n;
}
int on_the_pages() {
    int n = 0;
    for (const SwfQuad &q : ig_ui_drawn()) n += (q.y[0] + q.y[1] + q.y[2] + q.y[3]) / 4.f < 500.f && q.rgba >> 24;
    return n;
}
Sheets leaf_through(int look) { // the one that is open, each page looked at for so many frames
    Sheets s;
    s.up = ig_menu_up(OSK_UI_BOOK);
    ig_until(300, [] { ig_ui_drawn(); return osk_ui_book_shown() != 0; });
    ig_idle(20);
    s.want = letters(osk_ui_book_text(&s.lost));
    for (int left = -1, at = 0; s.up && s.spreads < 200; s.spreads++, left = at) {
        osk_ui_book_pages(&at);
        if (at == left) break;
        on_the_pages(), ig_idle(look); // (its pictures are asked for as it is looked at)
        const int n = on_the_pages();
        if (!s.spreads) s.first = n;
        s.drawn += n, s.empty += !n;
        ig_press(OSK_BTN_RIGHT, 6);
    }
    return s;
}
void shut() {
    for (int k = 0; k < 5 && osk_ui_active(); k++) ig_press(OSK_BTN_CIRCLE, 8);
    ig_menus_close(), osk_app_pause(0);
    ig_idle(3);
}
Sheets read(u32 form, int look = 1) {
    const int up = osk_ui_open_book(form, 0, 0, 0);
    if (!up) return {};
    osk_app_pause(1);
    return leaf_through(look);
}
// The GPU has no room for a moment: for the book's menu, for its pages, or for the picture in it.
void short_of_room() {
    const Sheets usual = read(0x1ACB9);
    shut();
    IG_CHECK(usual.up && usual.first > 0 && usual.drawn == usual.want, "a book has all its letters on its pages (%d of %d)", usual.drawn, usual.want);
    int there = 0, tried = 0;
    for (int refuse : {1, 3, 8})
        for (int after = 0; after < 12; after++, tried++) {
            ig_ui_refuse(refuse, after);
            const Sheets s = read(0x1ACB9, 90);
            ig_ui_refuse(0), shut();
            if (s.drawn == usual.want) there++;
            else ig_note("%d pictures refused after %d: %d of %d letters, %d on the first pages", refuse, after, s.drawn, usual.want, s.first);
        }
    IG_CHECK(there == tried, "short of memory for a moment as it opens, a book still has its text (%d of %d times)", there, tried);
    ig_ui_refuse(0);
    const Sheets map = read(0xF33CE); // "Treasure Map II": nothing but a picture
    shut();
    IG_CHECK(map.drawn == 1, "a treasure map is drawn (%d)", map.drawn);
}
// As he does it: chosen in his bag, and lying about in a room.
void from_bag_and_table() {
    for (const u32 form : {0x1ACB9u, 0xF692Du}) { // a book, a note
        OskItemInfo it{};
        osk_items_get(form, &it);
        osk_inv_add(osk_inv_player(), form, 1, 0);
        osk_ui_open_inventory(), osk_app_pause(1);
        const bool on = ig_menu_up(OSK_UI_INVENTORY) && ig_pick_all(it.name, 14);
        ig_press(OSK_BTN_CROSS, 10);
        const Sheets bag = leaf_through(1);
        shut();
        const Sheets usual = read(form);
        shut();
        IG_CHECK(on && bag.up && bag.first && bag.drawn == usual.drawn, "\"%s\" read from the bag has its text (%d letters, %d at first)", it.name, bag.drawn, bag.first);
    }
    const u32 note = 0xF6A5C; // in Bolli's house
    if (!ig_travel(0, 0x16BD6, {-140, -180, 330}, 3.14f)) { IG_CHECK(false, "Bolli's house"); return; }
    const bool near = ig_approach(note);
    ig_press(OSK_BTN_CROSS, 10);
    const Sheets s = leaf_through(1);
    IG_CHECK(near && s.up && s.first > 300, "a note on a table in Riften has its text (%d letters; \"%s\")", s.first, ig_prompt().c_str());
    shut();
}
void all(const char *file) {
    std::ifstream f(file);
    std::string line;
    int n = 0, bad = 0;
    while (f >> line) {
        const u32 form = (u32)std::strtoul(line.c_str(), nullptr, 16);
        const Sheets s = read(form);
        shut();
        const bool good = s.up && s.drawn == s.want && (!s.want || s.first) && !s.lost;
        n++, bad += !good;
        std::printf("BOOK %08X %s want %d drawn %d first %d spreads %d empty %d lost %u\n", form, good ? "ok" : "BAD", s.want, s.drawn, s.first, s.spreads, s.empty, s.lost), std::fflush(stdout);
    }
    IG_CHECK(!bad, "every book has all its letters on its pages (%d of %d have not)", bad, n);
}
} // namespace

void ig_books(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19700.f, -44700.f, 0.f}, 0.f, 13.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_until(900, ig_arrived), ig_idle(30), ig_hurry(true);
    if (const char *file = std::getenv("IG_BOOKS")) { all(file); return ig_shutdown(); }
    short_of_room();
    from_bag_and_table();
    ig_shutdown();
}
