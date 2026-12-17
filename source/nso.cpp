#include "nso.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>

#ifdef USE_SYSTEM_LZ4
#include <lz4.h>
#endif

namespace nso {

namespace {

// Upper sanity cap per segment (512 MiB) to prevent OOM on malformed NSO headers
constexpr u64 kMaxSegmentSize = 512ULL * 1024ULL * 1024ULL;

constexpr u32 kFlagTextCompressed   = (1u << 0);
constexpr u32 kFlagRodataCompressed = (1u << 1);
constexpr u32 kFlagDataCompressed   = (1u << 2);

std::string bytesToHex(const u8* data, size_t len) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

bool validateSegmentBounds(const NsoSegmentInfo& seg, u64 file_size, std::string& out_error) {
    if (seg.decompressed_size > kMaxSegmentSize || seg.compressed_size > kMaxSegmentSize) {
        out_error = "Segment " + seg.name + " exceeds 512 MiB sanity limit (malformed NSO0 header).";
        return false;
    }

    if (seg.compressed_size > 0) {
        if (seg.file_offset < sizeof(NsoHeader)) {
            out_error = "Segment " + seg.name + " file_offset overlaps NSO0 header.";
            return false;
        }
        const u64 end_off = static_cast<u64>(seg.file_offset) + static_cast<u64>(seg.compressed_size);
        if (end_off > file_size) {
            out_error = "Segment " + seg.name + " extends beyond end of NSO file (" +
                        std::to_string(end_off) + " > " + std::to_string(file_size) + ").";
            return false;
        }
    }

    if (seg.compressed) {
        if (seg.decompressed_size > 0 && seg.compressed_size == 0) {
            out_error = "Compressed segment " + seg.name + " has zero compressed_size.";
            return false;
        }
    } else {
        if (seg.compressed_size != seg.decompressed_size) {
            out_error = "Uncompressed segment " + seg.name + " size mismatch (file_size=" +
                        std::to_string(seg.compressed_size) + ", decompressed_size=" +
                        std::to_string(seg.decompressed_size) + ").";
            return false;
        }
    }

    return true;
}

} // namespace

bool decompressLz4Block(const u8* src,
                        size_t src_size,
                        u8* dst,
                        size_t expected_dst_size,
                        std::string& out_error) {
    if (expected_dst_size == 0) {
        if (src_size == 0) return true;
        out_error = "Non-empty compressed payload for 0-byte segment.";
        return false;
    }

    if (!src || !dst || src_size == 0) {
        out_error = "Invalid LZ4 buffer or empty compressed stream.";
        return false;
    }

#ifdef USE_SYSTEM_LZ4
    const int decoded = LZ4_decompress_safe(reinterpret_cast<const char*>(src),
                                            reinterpret_cast<char*>(dst),
                                            static_cast<int>(src_size),
                                            static_cast<int>(expected_dst_size));
    if (decoded < 0 || static_cast<size_t>(decoded) != expected_dst_size) {
        out_error = "liblz4 decompression failed or size mismatch (decoded=" +
                    std::to_string(decoded) + ", expected=" + std::to_string(expected_dst_size) + ").";
        return false;
    }
    return true;
#else
    const u8* ip = src;
    const u8* const iend = src + src_size;
    u8* op = dst;
    u8* const oend = dst + expected_dst_size;

    while (ip < iend) {
        const u8 token = *ip++;

        size_t lit_len = (token >> 4) & 0x0F;
        if (lit_len == 15) {
            while (true) {
                if (ip >= iend) {
                    out_error = "LZ4 corrupt stream: truncated literal length.";
                    return false;
                }
                const u8 s = *ip++;
                if (lit_len > kMaxSegmentSize) {
                    out_error = "LZ4 corrupt stream: literal length overflow.";
                    return false;
                }
                lit_len += s;
                if (s != 255) break;
            }
        }

        if (lit_len > static_cast<size_t>(iend - ip)) {
            out_error = "LZ4 corrupt stream: literal data exceeds input buffer.";
            return false;
        }
        if (lit_len > static_cast<size_t>(oend - op)) {
            out_error = "LZ4 corrupt stream: literal data exceeds decompressed output buffer.";
            return false;
        }

        if (lit_len > 0) {
            std::memcpy(op, ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }

        // Last LZ4 block sequence ends with literals only (no offset/match)
        if (ip == iend) {
            break;
        }

        if (static_cast<size_t>(iend - ip) < 2) {
            out_error = "LZ4 corrupt stream: truncated match offset.";
            return false;
        }
        const u16 offset = static_cast<u16>(ip[0]) | (static_cast<u16>(ip[1]) << 8);
        ip += 2;

        if (offset == 0) {
            out_error = "LZ4 corrupt stream: invalid zero match offset.";
            return false;
        }
        if (offset > static_cast<size_t>(op - dst)) {
            out_error = "LZ4 corrupt stream: match offset points before output buffer start.";
            return false;
        }

        size_t match_len = token & 0x0F;
        if (match_len == 15) {
            while (true) {
                if (ip >= iend) {
                    out_error = "LZ4 corrupt stream: truncated match length.";
                    return false;
                }
                const u8 s = *ip++;
                if (match_len > kMaxSegmentSize) {
                    out_error = "LZ4 corrupt stream: match length overflow.";
                    return false;
                }
                match_len += s;
                if (s != 255) break;
            }
        }
        match_len += 4; // LZ4 minimum match length is 4

        if (match_len > static_cast<size_t>(oend - op)) {
            out_error = "LZ4 corrupt stream: match copy exceeds output buffer.";
            return false;
        }

        // Byte-by-byte copy handles overlapping matches (e.g. RLE where offset < match_len)
        const u8* match_src = op - offset;
        for (size_t i = 0; i < match_len; ++i) {
            op[i] = match_src[i];
        }
        op += match_len;
    }

    const size_t actual_out = static_cast<size_t>(op - dst);
    if (actual_out != expected_dst_size) {
        out_error = "LZ4 decompressed size mismatch (got " + std::to_string(actual_out) +
                    " bytes, expected " + std::to_string(expected_dst_size) + " bytes).";
        return false;
    }

    return true;
#endif
}

NsoDecompressResult parseAndDecompressNso(const std::string& input_nso_path,
                                         const std::string& output_bin_path,
                                         const SegmentProgressCallback& progress_cb) {
    NsoDecompressResult res;
    res.output_path = output_bin_path;

    struct stat st {};
    if (stat(input_nso_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        res.error = "Cannot stat copied NSO file: " + input_nso_path;
        return res;
    }
    const u64 file_size = static_cast<u64>(st.st_size);
    if (file_size < sizeof(NsoHeader)) {
        res.error = "File is smaller than 256-byte NSO0 header (" + std::to_string(file_size) + " bytes).";
        return res;
    }

    FILE* in_fp = std::fopen(input_nso_path.c_str(), "rb");
    if (!in_fp) {
        res.error = "Failed to open NSO file: " + input_nso_path;
        return res;
    }

    NsoHeader hdr {};
    if (std::fread(&hdr, 1, sizeof(hdr), in_fp) != sizeof(hdr)) {
        std::fclose(in_fp);
        res.error = "Failed to read 256-byte NSO0 header.";
        return res;
    }

    if (std::memcmp(hdr.magic, "NSO0", 4) != 0) {
        std::fclose(in_fp);
        res.error = "Invalid NSO0 magic (expected 'NSO0'). This binary may not be a valid Switch NSO.";
        return res;
    }

    res.bss_size = hdr.bss_size;
    res.build_id_hex = bytesToHex(hdr.module_id, sizeof(hdr.module_id));
    res.dynstr = hdr.dynstr;
    res.dynsym = hdr.dynsym;

    NsoSegmentInfo text_seg;
    text_seg.name = ".text";
    text_seg.file_offset = hdr.text.file_offset;
    text_seg.memory_offset = hdr.text.memory_offset;
    text_seg.decompressed_size = hdr.text.decompressed_size;
    text_seg.compressed_size = hdr.text_file_size;
    text_seg.compressed = (hdr.flags & kFlagTextCompressed) != 0;

    NsoSegmentInfo rodata_seg;
    rodata_seg.name = ".rodata";
    rodata_seg.file_offset = hdr.rodata.file_offset;
    rodata_seg.memory_offset = hdr.rodata.memory_offset;
    rodata_seg.decompressed_size = hdr.rodata.decompressed_size;
    rodata_seg.compressed_size = hdr.rodata_file_size;
    rodata_seg.compressed = (hdr.flags & kFlagRodataCompressed) != 0;

    NsoSegmentInfo data_seg;
    data_seg.name = ".data";
    data_seg.file_offset = hdr.data.file_offset;
    data_seg.memory_offset = hdr.data.memory_offset;
    data_seg.decompressed_size = hdr.data.decompressed_size;
    data_seg.compressed_size = hdr.data_file_size;
    data_seg.compressed = (hdr.flags & kFlagDataCompressed) != 0;

    res.segments = {text_seg, rodata_seg, data_seg};

    for (const auto& seg : res.segments) {
        std::string bound_err;
        if (!validateSegmentBounds(seg, file_size, bound_err)) {
            std::fclose(in_fp);
            res.error = bound_err;
            return res;
        }
    }

    FILE* out_fp = std::fopen(output_bin_path.c_str(), "wb");
    if (!out_fp) {
        std::fclose(in_fp);
        res.error = "Failed to open decompressed output file for writing: " + output_bin_path;
        return res;
    }

    u64 current_out_offset = 0;
    for (size_t idx = 0; idx < res.segments.size(); ++idx) {
        NsoSegmentInfo& seg = res.segments[idx];
        seg.output_offset = current_out_offset;

        if (progress_cb) {
            progress_cb(idx, res.segments.size(), seg.name, 0.0);
        }

        if (seg.decompressed_size == 0) {
            if (progress_cb) {
                progress_cb(idx, res.segments.size(), seg.name, 1.0);
            }
            continue;
        }

        if (std::fseek(in_fp, static_cast<long>(seg.file_offset), SEEK_SET) != 0) {
            std::fclose(in_fp);
            std::fclose(out_fp);
            res.error = "Failed to seek to segment " + seg.name + " in NSO file.";
            return res;
        }

        std::unique_ptr<u8[]> in_buf(new (std::nothrow) u8[seg.compressed_size]);
        if (!in_buf) {
            std::fclose(in_fp);
            std::fclose(out_fp);
            res.error = "Out of memory reading segment " + seg.name + " (" +
                        std::to_string(seg.compressed_size) + " bytes). Try launching via title override for Full RAM.";
            return res;
        }

        if (std::fread(in_buf.get(), 1, seg.compressed_size, in_fp) != seg.compressed_size) {
            std::fclose(in_fp);
            std::fclose(out_fp);
            res.error = "Failed to read segment " + seg.name + " payload from NSO file.";
            return res;
        }

        if (progress_cb) {
            progress_cb(idx, res.segments.size(), seg.name, 0.35);
        }

        if (seg.compressed) {
            std::unique_ptr<u8[]> out_buf(new (std::nothrow) u8[seg.decompressed_size]);
            if (!out_buf) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                res.error = "Out of memory decompressing segment " + seg.name + " (" +
                            std::to_string(seg.decompressed_size) + " bytes). Launch via title override for Full RAM.";
                return res;
            }

            std::string lz4_err;
            if (!decompressLz4Block(in_buf.get(),
                                    seg.compressed_size,
                                    out_buf.get(),
                                    seg.decompressed_size,
                                    lz4_err)) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                res.error = "Segment " + seg.name + ": " + lz4_err;
                return res;
            }

            // Free compressed input buffer before writing output
            in_buf.reset();

            if (progress_cb) {
                progress_cb(idx, res.segments.size(), seg.name, 0.75);
            }

            if (std::fwrite(out_buf.get(), 1, seg.decompressed_size, out_fp) != seg.decompressed_size) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                res.error = "Failed to write decompressed segment " + seg.name + " to SD card.";
                return res;
            }
        } else {
            if (std::fwrite(in_buf.get(), 1, seg.decompressed_size, out_fp) != seg.decompressed_size) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                res.error = "Failed to write uncompressed segment " + seg.name + " to SD card.";
                return res;
            }
        }

        current_out_offset += seg.decompressed_size;
        if (progress_cb) {
            progress_cb(idx, res.segments.size(), seg.name, 1.0);
        }
    }

    std::fclose(in_fp);
    if (std::fclose(out_fp) != 0) {
        res.error = "Failed to flush decompressed binary to SD card: " + output_bin_path;
        return res;
    }

    res.total_decompressed_size = current_out_offset;
    res.success = true;
    return res;
}

void lookupSegment(const NsoDecompressResult& layout,
                   u64 decompressed_offset,
                   std::string& out_segment_name,
                   u64& out_segment_offset) {
    for (const auto& seg : layout.segments) {
        if (seg.decompressed_size == 0) continue;
        const u64 seg_start = seg.output_offset;
        const u64 seg_end = seg_start + seg.decompressed_size;
        if (decompressed_offset >= seg_start && decompressed_offset < seg_end) {
            out_segment_name = seg.name;
            out_segment_offset = static_cast<u64>(seg.memory_offset) + (decompressed_offset - seg_start);
            return;
        }
    }
    out_segment_name = "unknown";
    out_segment_offset = decompressed_offset;
}

} // namespace nso
