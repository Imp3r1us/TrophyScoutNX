#pragma once

// The player's own console keys (Lockpick_RCM's prod.keys, and title.keys for title keys), read from the SD
// card. Only the names found are ever logged, never the values.
#include "types.h"

#include <array>
#include <string>
#include <unordered_map>

using Key16 = std::array<u8, 16>;

struct KeySet {
    u8 header_key[32] = {};
    bool has_header_key = false;
    Key16 key_area_key_application[32] = {};
    bool has_key_area_key_application[32] = {};
    Key16 titlekek[32] = {};
    bool has_titlekek[32] = {};
    std::unordered_map<std::string, Key16> title_keys;   // rights id (lowercase hex) -> title key as in title.keys (encrypted with titlekek_XX)
    std::string loaded_from;                             // files read, for the log
};

namespace keys {

// "name = hex" lines. prod.keys names (header_key, key_area_key_application_XX, titlekek_XX) and title.keys
// lines (32 hex digits of rights id = title key) can be mixed. Returns false if the file can't be opened.
bool loadFile(const std::string& path, KeySet& ks);

// Parses one file's text (exposed for the tests).
void parseText(const std::string& text, KeySet& ks);

// Loads every prod.keys / title.keys found in the usual places. True if a header key was found.
bool loadDefault(KeySet& ks);

std::string hexOf(const u8* data, size_t n);

} // namespace keys
