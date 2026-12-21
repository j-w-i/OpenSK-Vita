// The game's text in every language Skyrim (2011) was sold in: code pages, the files each language's text comes in, and
// the characters its fonts have to hold. Everything the converters write is UTF-8, and the engine draws UTF-8
// (shared/include/osk/utf8.h).
//
// The string tables are bytes in the Windows code page of their language (1252 west, 1250 Polish and Czech, 1251
// Russian) and UTF-8 for Japanese; the menus' Translate_LANGUAGE.txt is UTF-16.
#pragma once

#include <osk/types.h>

#include <map>
#include <set>
#include <string>
#include <vector>

namespace osk {
namespace text {

enum class Encoding { Cp1252, Cp1250, Cp1251, Utf8 };

// By the language's name as the string tables carry it, in any case. Unknown languages are taken as western.
Encoding encoding_of(const std::string &lang);

u32 cp_to_unicode(Encoding e, u8 c);  // one byte of a code page; 0 where the page has no character
void append_utf8(std::string &out, u32 c);
// Next character of valid UTF-8 at s[i] (i moves on); false when the bytes there are not UTF-8 (i stays).
bool next_utf8(const std::string &s, size_t &i, u32 &c);
bool is_utf8(const std::string &s);
bool is_ascii(const std::string &s);

// One string of the game as UTF-8. `table_utf8`: the table it is from holds UTF-8 whatever its language (translations
// made for later editions do). In western text the odd piece of UTF-8 between code page bytes, which the French books
// have, is read as what it is.
std::string to_utf8(const std::string &raw, Encoding e, bool table_utf8 = false);

// Whether the strings of a table are UTF-8 rather than code page bytes: nearly all of those with other than ASCII are
// valid UTF-8. One string alone cannot tell (capital Polish and Russian words can happen to be valid UTF-8).
struct Utf8Vote {
    size_t valid = 0, invalid = 0;
    void add(const std::string &s) {
        if (!is_ascii(s)) (is_utf8(s) ? valid : invalid)++;
    }
    bool utf8() const { return valid > invalid * 20; }
};

// "$KEY<tab>text" lines of a Translate_LANGUAGE.txt: UTF-16 with either byte order, or UTF-8.
std::map<std::string, std::string> parse_translate(const std::vector<u8> &file, Encoding fallback);

// The path of `rel` below `dir` as the disk spells it: on a case-sensitive disk "Strings/Skyrim_German.STRINGS" can be
// "strings/skyrim_german.strings". Empty when there is no such file.
std::string find_file(const std::string &dir, const std::string &rel);

// The menus' words: Interface/Translate_<lang>.txt loose or in the interface archives. A word the language's file lacks
// (or the whole file) comes from the English one, so no menu shows a bare "$KEY". `note` says what was missing.
std::map<std::string, std::string> load_translate(const std::string &data_dir, const std::string &lang, std::string *note);

// The characters beyond ASCII a language's texts can ask for: its alphabet in both cases and everything in the game's
// string tables and menu words.
std::set<u32> charset(const std::string &data_dir, const std::string &lang);
std::vector<u32> alphabet(const std::string &lang);  // beyond Latin-1

// A character that can stand in for one a font does not have: the letter without its accent, straight quotes for
// curly ones; 0 when there is none.
u32 plain_form(u32 c);

inline bool is_wide(u32 c) { return c >= 0x2E80 && c <= 0xFFEF; }  // kana, kanji, full-width forms

}  // namespace text
}  // namespace osk
