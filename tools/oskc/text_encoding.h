// The game's text, turned into UTF-8 (which is what everything in the engine reads).
// Skyrim's string tables are in the code page of their language: 1252 for the western ones, 1250 for Polish and Czech,
// 1251 for Russian; Japanese ones, and many translators' own, are UTF-8 already. Interface/Translate_<LANGUAGE>.txt is UTF-16.
#pragma once
#include <map>
#include <string>
#include <vector>

#include <osk/types.h>

namespace oska {

bool valid_utf8(const std::string &s);
std::string to_utf8(const std::string &raw, const std::string &lang);
std::string utf8_of(u32 code);
// "$KEY<tab>text" lines; `$KEY` without a text means KEY itself is shown, and is left out.
void parse_translate(const std::vector<u8> &file, std::map<std::string, std::string> &out);
// Whether the menus' fonts are baked with that character: what the language is written in, and what every one uses.
bool language_has(const std::string &lang, u32 code);

}  // namespace oska
