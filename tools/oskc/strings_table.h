// Skyrim localized string tables (Strings/<Plugin>_<Lang>.STRINGS / .DLSTRINGS / .ILSTRINGS). Owner: B2.
// Layout: u32 count, u32 data_size, count x {u32 id, u32 offset}, data. STRINGS entries are NUL-terminated;
// DL/ILSTRINGS entries are u32 length (incl. NUL) + bytes. Offsets are relative to the data block.
#pragma once

#include <osk/types.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace osk {
namespace esm {

class StringTables {
public:
    // Parse one table from memory. `kind` 0 = STRINGS (zstring), 1 = DL/ILSTRINGS (length-prefixed).
    bool add_table(const std::string &plugin_name, const u8 *data, size_t size, int kind);
    // Load <dir>/<stem>_<lang>.{STRINGS,DLSTRINGS,ILSTRINGS} for a plugin ("Skyrim.esm" -> stem "Skyrim").
    // Returns the number of tables loaded. The texts come out as UTF-8.
    int load_for_plugin(const std::string &strings_dir, const std::string &plugin_name, const std::string &lang);
    std::string lookup(const std::string &plugin_name, u32 id) const;
    // Like lookup() but distinguishes a missing id from an empty string (B3 validation).
    bool find(const std::string &plugin_name, u32 id, std::string &out) const;
    size_t size() const;
    // The language of the tables loaded; a plugin that carries its texts itself is taken to be written in it too.
    const std::string &lang() const { return lang_; }

private:
    // key: lowercase plugin name
    std::unordered_map<std::string, std::unordered_map<u32, std::string>> tables_;
    std::string lang_ = "English";
};

}  // namespace esm
}  // namespace osk
