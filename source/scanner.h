#pragma once

#include "game_selector.h"
#include "nso.h"

#include "types.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum class MatchEncoding {
    Ascii,
    Utf16LE
};

struct ScanMatch {
    std::string keyword;
    MatchEncoding encoding = MatchEncoding::Ascii;
    u64 offset = 0;
    std::string segment_name;
    u64 segment_offset = 0;
    std::string context;
};

struct ScanResult {
    bool success = false;
    std::string error;
    u64 bytes_scanned = 0;
    bool truncated = false;
    std::vector<std::string> keywords;
    std::vector<ScanMatch> matches;
};

namespace scanner {

inline constexpr size_t kScanChunkBytes   = 128 * 1024; // 128 KB streaming chunk
inline constexpr size_t kMinOverlapBytes  = 64;         // Minimum 64-byte boundary overlap
inline constexpr size_t kMaxMatches       = 50000;

using ScanProgressCallback = std::function<void(u64 bytes_done, u64 total_bytes, size_t matches_found)>;

std::vector<std::string> loadKeywords(const std::string& keywords_path,
                                      bool create_default_if_missing = true);

ScanResult scanBinaryChunked(const std::string& decompressed_bin_path,
                             const NsoDecompressResult& nso_layout,
                             const std::vector<std::string>& keywords,
                             const ScanProgressCallback& progress_cb = nullptr);

bool writeReports(const GameTarget& target,
                  const NsoDecompressResult& nso_layout,
                  const ScanResult& scan_res,
                  const std::string& txt_output_path,
                  const std::string& json_output_path,
                  std::string& out_error);

} // namespace scanner
