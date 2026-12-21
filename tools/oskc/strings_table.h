// Skyrim localized string tables (Strings/<Plugin>_<Lang>.STRINGS / .DLSTRINGS / .ILSTRINGS). Owner: B2.
// Everything handed out is UTF-8: the tables hold bytes in the code page of their language (game_text.h).
// Layout: u32 count, u32 data_size, count x {u32 id, u32 offset}, data. STRINGS entries are NUL-terminated;
// DL/ILSTRINGS entries are u32 length (incl. NUL) + bytes. Offsets are relative to the data block.
#pragma once

#include "game_text.h"

#include <osk/types.h>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace osk {
namespace esm {

class StringTables {
public:
    // Parse one table from memory. `kind` 0 = STRINGS (zstring), 1 = DL/ILSTRINGS (length-prefixed).
    bool add_table(const std::string &plugin_name, const u8 *data, size_t size, int kind,
                   text::Encoding enc = text::Encoding::Cp1252);
    // Load <dir>/<stem>_<lang>.{STRINGS,DLSTRINGS,ILSTRINGS} for a plugin ("Skyrim.esm" -> stem "Skyrim"), whatever the
    // case of the names; a table that is not there comes from the archives beside <dir> (strings/ in <stem>.bsa and
    // "Skyrim - Interface.bsa"), else from the English one with a warning, so its texts are not empty.
    // Returns the number of tables loaded.
    int load_for_plugin(const std::string &strings_dir, const std::string &plugin_name, const std::string &lang);
    std::string lookup(const std::string &plugin_name, u32 id) const;
    // Like lookup() but distinguishes a missing id from an empty string (B3 validation).
    bool find(const std::string &plugin_name, u32 id, std::string &out) const;
    size_t size() const;
    void each(const std::function<void(const std::string &)> &f) const;
    // Text written into a plugin without string tables, as UTF-8 (the language of the last load_for_plugin).
    std::string inline_text(const u8 *data, size_t size) const;

private:
    text::Encoding enc_ = text::Encoding::Cp1252;
    // key: lowercase plugin name
    std::unordered_map<std::string, std::unordered_map<u32, std::string>> tables_;
};

}  // namespace esm
}  // namespace osk
