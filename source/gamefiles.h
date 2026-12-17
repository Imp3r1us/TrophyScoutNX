#pragma once

// A game's files (its romfs), however they were opened: mounted by the system, or decrypted from the base
// game's program NCA with prod.keys. Portable, so the engine scanners can be tested on a PC.
#include "types.h"

#include <functional>
#include <string>
#include <vector>

struct GameFile {
    std::string path;   // "/Data/Managed/Metadata/global-metadata.dat"
    u64 size = 0;
    u64 data_offset = 0;   // used by the RomFS reader
};

struct GameFiles {
    std::vector<GameFile> files;
    std::string how;    // "mounted with its update", "base game NCA (decrypted)"...
    std::function<bool(const GameFile& f, u64 offset, void* buf, size_t n)> read;

    const GameFile* find(const std::string& path) const;   // case-insensitive
};

namespace romfs {

// Lists a RomFS image (header + directory / file tables) read through `read` (offsets within the image).
bool open(u64 image_size,
          const std::function<bool(u64 offset, void* buf, size_t n)>& read,
          GameFiles& out,
          std::string& why);

} // namespace romfs
