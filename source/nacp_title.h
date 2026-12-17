#pragma once

// The title entries of a NACP (control.nacp, 0x4000 bytes), one per language: Name (0x200) and Publisher
// (0x100). [21.0.0+] TitlesDataFormat (0x3215) 1 means the 0x3000 title area is Deflate-compressed: a u16
// DataSize, then the data, which holds more than the 16 entries of the plain layout (Polish, Thai...).
// Portable: no libnx, so the host tests can run it.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nacp {

constexpr size_t kNacpSize = 0x4000;
constexpr size_t kTitleArea = 0x3000;
constexpr size_t kEntrySize = 0x300;
constexpr size_t kFormatOffset = 0x3215;

// The title area as plain entries (kEntrySize each). Format 0: the area as it is. Format 1: inflated (zlib
// stream, else raw Deflate; with DataSize as the input length, else the whole area). `diag` says which
// format and, if it failed, why.
bool titleEntries(const uint8_t* nacp, size_t size, std::vector<uint8_t>& entries, std::string& diag);

// A NACP name as text: valid UTF-8, no control characters.
bool validName(const char* p, size_t max);

} // namespace nacp
