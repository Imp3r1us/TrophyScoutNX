#pragma once

#include "types.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct NsoSegmentHeader {
    u32 file_offset;
    u32 memory_offset;
    u32 decompressed_size;
};

struct NsoRelativeExtent {
    u32 offset;
    u32 size;
};

struct NsoHeader {
    char magic[4];                 // "NSO0"
    u32 version;
    u32 reserved;
    u32 flags;                     // bit 0: text lz4, bit 1: rodata lz4, bit 2: data lz4
    NsoSegmentHeader text;
    u32 module_name_offset;
    NsoSegmentHeader rodata;
    u32 module_name_size;
    NsoSegmentHeader data;
    u32 bss_size;
    u8 module_id[0x20];
    u32 text_file_size;
    u32 rodata_file_size;
    u32 data_file_size;
    u8 reserved2[0x1C];
    NsoRelativeExtent api_info;
    NsoRelativeExtent dynstr;
    NsoRelativeExtent dynsym;
    u8 text_hash[0x20];
    u8 rodata_hash[0x20];
    u8 data_hash[0x20];
};

static_assert(sizeof(NsoHeader) == 0x100, "NsoHeader size must be 0x100 bytes");

struct NsoSegmentInfo {
    std::string name;
    u32 file_offset = 0;
    u32 memory_offset = 0;
    u32 compressed_size = 0;
    u32 decompressed_size = 0;
    bool compressed = false;
    u64 output_offset = 0;
};

struct NsoDecompressResult {
    bool success = false;
    std::string error;
    std::string output_path;
    u64 total_decompressed_size = 0;
    std::vector<NsoSegmentInfo> segments;
    u32 bss_size = 0;
    std::string build_id_hex;
    // Offsets relative to the start of .rodata (as in the NSO header): dynamic symbols and their names.
    NsoRelativeExtent dynstr {0, 0};
    NsoRelativeExtent dynsym {0, 0};
};

namespace nso {

using SegmentProgressCallback = std::function<void(size_t seg_index,
                                                   size_t seg_count,
                                                   const std::string& seg_name,
                                                   double progress_01)>;

bool decompressLz4Block(const u8* src,
                        size_t src_size,
                        u8* dst,
                        size_t expected_dst_size,
                        std::string& out_error);

NsoDecompressResult parseAndDecompressNso(const std::string& input_nso_path,
                                         const std::string& output_bin_path,
                                         const SegmentProgressCallback& progress_cb = nullptr);

void lookupSegment(const NsoDecompressResult& layout,
                   u64 decompressed_offset,
                   std::string& out_segment_name,
                   u64& out_segment_offset);

} // namespace nso
