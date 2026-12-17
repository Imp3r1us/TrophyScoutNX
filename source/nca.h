#pragma once

// Reads a file out of an installed game's program NCA (its ExeFS: "main"), decrypting it with the player's
// keys, the way hactool does: header (AES-XTS, header_key), section key (key area with
// key_area_key_application_XX, or the title key: title.keys, else the ticket decrypted with titlekek_XX),
// then the ExeFS section (AES-CTR) and its PFS0. Portable: the console supplies the reads and the ticket.
#include "keys.h"

#include <functional>
#include <string>

namespace nca {

struct Source {
    u64 size = 0;
    std::function<bool(u64 offset, void* buf, size_t n)> read;
};

// Encrypted title key from the game's ticket. Return false (and say why) if there is none.
using TicketLookup = std::function<bool(const u8 rights_id[16], u8 enc_title_key[16], std::string& why)>;

using Log = std::function<void(const std::string& line)>;

// Writes the ExeFS file `name` (e.g. "main") through `sink`, in order. out_size = its size.
bool extractExefsFile(const Source& src,
                      const KeySet& ks,
                      const TicketLookup& ticket,
                      const char* name,
                      const std::function<bool(const u8* data, size_t n)>& sink,
                      u64& out_size,
                      std::string& why,
                      const std::function<void(u64 done, u64 total)>& progress = nullptr,
                      const Log& log = nullptr);

// Decrypted view of the NCA's RomFS data (IVFC level 6, decompressed if the section is compressed), to give
// to romfs::open. Base game NCAs only: an update's RomFS is a BKTR patch over the base game's.
// Time spent in compressed RomFS sections since the last reset: reading the stored blocks (SD card, decryption,
// BKTR) and decompressing them. Logged after a game's files are searched, to see which is slow.
struct CompressedStats {
    u64 blocks = 0, calls = 0, read_bytes = 0, out_bytes = 0;
    double read_seconds = 0, lz4_seconds = 0;
};
CompressedStats compressedStats();
void resetCompressedStats();

bool openRomfs(const Source& src, const KeySet& ks, const TicketLookup& ticket, Source& out, std::string& why,
               const Log& log = nullptr);

// The update's RomFS (a BKTR patch section: relocation table + AES-CTR-EX subsections) over the base game's: the
// game's files as the update has them, matching the update's main. Both NCAs are decrypted with the player's
// keys (each its own title key).
bool openPatchedRomfs(const Source& base, const Source& update, const KeySet& ks, const TicketLookup& ticket,
                      Source& out, std::string& why, const Log& log = nullptr);

} // namespace nca
