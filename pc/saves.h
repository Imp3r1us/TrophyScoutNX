#pragma once

// Batch pipeline (PC only): save snapshots as an independent way to find achievement conditions.
//
// Input: <saves>/<snapshot>/ folders (sorted by name: 01_start, 02_after_boss...), each a copy of the game's save
// folder exported by the user. <snapshot>/snapshot.txt may say what happened since the previous snapshot:
//     event: earned ACH_BOSS          (or "idle" when nothing was done)
// Files are compared across snapshots by relative path. JSON (source/json.h) and key=value text are compared by
// key; other files by aligned 32-bit words (both byte orders considered). Compressed, archived or high-entropy files
// are reported with the limitation and not read as raw bytes. Every field is a candidate with a category, never a
// rule: playtime, timestamps, checksums and other progression change too.
#include "json.h"
#include "reflist.h"

#include <string>
#include <vector>

namespace scout {

struct SaveField {
    std::string file;
    std::string location;     // "0x01A4" (binary) or "player.stats.kills" (JSON / text)
    std::string type;         // u8, u32, f32, u64, bool, number, string, block
    std::string endianness;   // little, big, n/a
    std::vector<std::string> values;   // one per snapshot holding the file
    size_t transitions = 0, changed = 0;
    std::string category;     // boolean_flag, bitfield, counter, timestamp_like, playtime_like, checksum_like, value
    bool noise = false;       // timestamp_like, playtime_like, checksum_like
    bool event_specific = false;       // changed only across transitions with an event, never across idle ones
    std::vector<std::string> changed_in;   // "02_after_boss (earned ACH_BOSS)"
    std::string context;      // binary: bytes around it in the first snapshot (hex)
    std::string correlation;  // the achievement it may be about, and why (heuristic)
    std::string correlated;   // that achievement's id (or name)
};

struct SaveFile {
    std::string path;
    std::string format;       // json, text, binary, gvas, nrbf, gzip, zlib, zstd, lz4, zip, high_entropy, empty
    std::string limitation;   // why it wasn't (fully) analyzed, and what's missing
    size_t snapshots = 0;     // how many snapshots hold it
    std::vector<SaveField> fields;
    size_t fields_total = 0;  // before the cap
};

struct Snapshot {
    std::string label, dir, event;
};

struct SaveReport {
    std::vector<Snapshot> snapshots;
    std::vector<SaveFile> files;
    std::vector<std::string> warnings;
    size_t promising = 0;     // non-noise flags / bitfields / counters that are event-specific or correlated
};

inline constexpr size_t kMaxFieldsPerFile = 200;

SaveReport analyzeSaves(const std::string& saves_dir, const std::vector<reflist::Entry>& definitions);
json::Value saveJson(const SaveReport& r);

// Exposed for the tests.
std::string detectFormat(const std::string& bytes, std::string& limitation);
double entropy(const std::string& bytes);
std::vector<SaveField> diffBinary(const std::string& file, const std::vector<std::string>& versions);
std::vector<SaveField> diffKeyed(const std::string& file, const std::vector<std::string>& versions, bool json_format);

} // namespace scout
