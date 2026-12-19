#pragma once

// Atmosphere's cheat service (dmnt:cht, not in libnx): the commands EdiZon / Breeze use to read a running game's
// memory. Used by "check the running game" (livecheck) and the memory search (memscreen). Switch only.
#include <switch.h>

#include <string>
#include <vector>

namespace dmnt {

struct Extents {
    u64 base;
    u64 size;
};
struct CheatProcessMetadata {
    u64 process_id;
    u64 title_id;
    Extents main_nso;
    Extents heap;
    Extents alias;
    Extents address_space;
    u8 main_nso_build_id[0x20];
};
static_assert(sizeof(CheatProcessMetadata) == 0x70, "dmnt:cht metadata");

struct MemInfo {   // svc::MemoryInfo
    u64 addr, size;
    u32 type, attr, perm, ipc_refcount, device_refcount, padding;
};

enum class Open { Ok, NoService, NoGame, NoMetadata };
// Opens the service and attaches to the running game (forcing it open when no cheat process is attached).
Open open(CheatProcessMetadata& meta);
void close();

Result readMemory(u64 address, void* buffer, size_t size);
Result queryMemory(u64 address, MemInfo& out);

// Readable + writable data regions (no code), with their address-space kind, as memsearch::Region would want them:
// base, size, and 0 main / 1 heap / 2 alias / 3 other.
struct Range {
    u64 base, size;
    int kind;
};
std::vector<Range> dataRegions(const CheatProcessMetadata& meta);

} // namespace dmnt
