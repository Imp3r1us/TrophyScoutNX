#include "scanner.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>

namespace scanner {

namespace {

inline u8 asciiLower(u8 c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<u8>(c + ('a' - 'A')) : c;
}

std::string trimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerAsciiStr(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(asciiLower(static_cast<u8>(c)));
    }
    return s;
}

// Decode a UTF-8 string into UTF-16LE bytes (BMP codepoints; ASCII case-folded to lowercase)
std::vector<u8> encodeUtf16LeLower(const std::string& utf8) {
    std::vector<u8> out;
    out.reserve(utf8.size() * 2);

    size_t i = 0;
    while (i < utf8.size()) {
        u32 cp = 0;
        u8 b0 = static_cast<u8>(utf8[i]);
        if (b0 < 0x80) {
            cp = asciiLower(b0);
            ++i;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<u8>(utf8[i + 1]) & 0x3F);
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((b0 & 0x0F) << 12) |
                 ((static_cast<u8>(utf8[i + 1]) & 0x3F) << 6) |
                 (static_cast<u8>(utf8[i + 2]) & 0x3F);
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((b0 & 0x07) << 18) |
                 ((static_cast<u8>(utf8[i + 1]) & 0x3F) << 12) |
                 ((static_cast<u8>(utf8[i + 2]) & 0x3F) << 6) |
                 (static_cast<u8>(utf8[i + 3]) & 0x3F);
            i += 4;
        } else {
            cp = b0;
            ++i;
        }

        if (cp <= 0xFFFF) {
            out.push_back(static_cast<u8>(cp & 0xFF));
            out.push_back(static_cast<u8>((cp >> 8) & 0xFF));
        } else {
            cp -= 0x10000;
            u16 hi = static_cast<u16>(0xD800 + (cp >> 10));
            u16 lo = static_cast<u16>(0xDC00 + (cp & 0x3FF));
            out.push_back(static_cast<u8>(hi & 0xFF));
            out.push_back(static_cast<u8>((hi >> 8) & 0xFF));
            out.push_back(static_cast<u8>(lo & 0xFF));
            out.push_back(static_cast<u8>((lo >> 8) & 0xFF));
        }
    }
    return out;
}

struct CompiledKeyword {
    std::string raw;
    std::vector<u8> ascii_lower;
    std::vector<u8> utf16le_lower;
};

std::string sanitizeAsciiContext(const u8* data, size_t len) {
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        u8 c = data[i];
        if (c >= 0x20 && c < 0x7F) {
            out.push_back(static_cast<char>(c));
        } else if (c == '\t' || c == '\r' || c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back('.');
        }
    }
    return out;
}

std::string sanitizeUtf16Context(const u8* data, size_t byte_len, size_t match_rel_offset) {
    // Keep 2-byte alignment relative to match start
    size_t start = (match_rel_offset & 1);
    std::string out;
    out.reserve(byte_len / 2);
    for (size_t i = start; i + 1 < byte_len; i += 2) {
        u8 lo = data[i];
        u8 hi = data[i + 1];
        if (hi == 0 && lo >= 0x20 && lo < 0x7F) {
            out.push_back(static_cast<char>(lo));
        } else if (hi == 0 && (lo == '\t' || lo == '\r' || lo == '\n')) {
            out.push_back(' ');
        } else {
            out.push_back('.');
        }
    }
    return out;
}

std::string extractContext(const u8* chunk_buf,
                           size_t chunk_len,
                           u64 chunk_file_offset,
                           u64 match_file_offset,
                           size_t match_byte_len,
                           MatchEncoding enc,
                           FILE* ctx_fp) {
    constexpr u64 kBefore = 24;
    constexpr u64 kAfter  = 40;

    const u64 ctx_start = (match_file_offset > kBefore) ? (match_file_offset - kBefore) : 0;
    const u64 ctx_end   = match_file_offset + match_byte_len + kAfter;
    const size_t want_len = static_cast<size_t>(ctx_end - ctx_start);

    const u64 chunk_end = chunk_file_offset + chunk_len;

    const u8* raw_ptr = nullptr;
    size_t raw_len = 0;
    std::array<u8, 256> temp_buf {};

    if (ctx_start >= chunk_file_offset && ctx_end <= chunk_end) {
        raw_ptr = chunk_buf + static_cast<size_t>(ctx_start - chunk_file_offset);
        raw_len = want_len;
    } else if (ctx_fp) {
        const size_t clamped = std::min(want_len, temp_buf.size());
        if (std::fseek(ctx_fp, static_cast<long>(ctx_start), SEEK_SET) == 0) {
            raw_len = std::fread(temp_buf.data(), 1, clamped, ctx_fp);
            raw_ptr = temp_buf.data();
        }
    }

    if (!raw_ptr || raw_len == 0) {
        // Fallback to match window inside chunk_buf
        const size_t rel = static_cast<size_t>(match_file_offset - chunk_file_offset);
        const size_t avail = (rel < chunk_len) ? std::min(match_byte_len, chunk_len - rel) : 0;
        if (avail == 0) return "";
        return (enc == MatchEncoding::Ascii)
                   ? sanitizeAsciiContext(chunk_buf + rel, avail)
                   : sanitizeUtf16Context(chunk_buf + rel, avail, 0);
    }

    if (enc == MatchEncoding::Ascii) {
        return sanitizeAsciiContext(raw_ptr, raw_len);
    }
    const size_t match_rel = static_cast<size_t>(match_file_offset - ctx_start);
    return sanitizeUtf16Context(raw_ptr, raw_len, match_rel);
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

const char* encodingName(MatchEncoding enc) {
    return (enc == MatchEncoding::Ascii) ? "ASCII" : "UTF-16LE";
}

} // namespace

std::vector<std::string> loadKeywords(const std::string& keywords_path,
                                      bool create_default_if_missing) {
    std::vector<std::string> result;
    std::vector<std::string> seen_lower;

    FILE* fp = std::fopen(keywords_path.c_str(), "rb");
    if (fp) {
        char line[512];
        while (std::fgets(line, sizeof(line), fp)) {
            std::string kw = trimWhitespace(line);
            if (kw.empty() || kw[0] == '#') continue;

            std::string lower = toLowerAsciiStr(kw);
            if (std::find(seen_lower.begin(), seen_lower.end(), lower) == seen_lower.end()) {
                seen_lower.push_back(std::move(lower));
                result.push_back(std::move(kw));
            }
        }
        std::fclose(fp);
    } else if (create_default_if_missing) {
        FILE* out = std::fopen(keywords_path.c_str(), "wb");
        if (out) {
            const char* starter =
                "# One keyword per line (case-insensitive, ASCII & UTF-16LE)\n"
                "achievement\n"
                "trophy\n"
                "unlock\n";
            std::fwrite(starter, 1, std::strlen(starter), out);
            std::fclose(out);
        }
    }

    if (result.empty()) {
        result = {"achievement", "trophy", "unlock"};
    }
    return result;
}

ScanResult scanBinaryChunked(const std::string& decompressed_bin_path,
                             const NsoDecompressResult& nso_layout,
                             const std::vector<std::string>& keywords,
                             const ScanProgressCallback& progress_cb) {
    ScanResult res;
    res.keywords = keywords;

    if (keywords.empty()) {
        res.error = "No keywords provided for scanning.";
        return res;
    }

    struct stat st {};
    if (stat(decompressed_bin_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        res.error = "Decompressed binary not found: " + decompressed_bin_path;
        return res;
    }
    const u64 total_size = static_cast<u64>(st.st_size);

    std::vector<CompiledKeyword> compiled;
    size_t max_pattern_bytes = 0;
    for (const auto& kw : keywords) {
        if (kw.empty()) continue;
        CompiledKeyword ck;
        ck.raw = kw;
        ck.ascii_lower.reserve(kw.size());
        for (unsigned char c : kw) {
            ck.ascii_lower.push_back(asciiLower(c));
        }
        ck.utf16le_lower = encodeUtf16LeLower(kw);
        max_pattern_bytes = std::max(max_pattern_bytes, ck.ascii_lower.size());
        max_pattern_bytes = std::max(max_pattern_bytes, ck.utf16le_lower.size());
        compiled.push_back(std::move(ck));
    }

    if (compiled.empty()) {
        res.error = "All configured keywords are empty.";
        return res;
    }

    // At least 64 bytes overlap; expand automatically if a keyword exceeds 64 bytes
    const size_t overlap_bytes = std::min<size_t>(4096, std::max(kMinOverlapBytes, max_pattern_bytes));

    std::array<std::vector<size_t>, 256> ascii_buckets;
    std::array<std::vector<size_t>, 256> utf16_buckets;
    for (size_t idx = 0; idx < compiled.size(); ++idx) {
        if (!compiled[idx].ascii_lower.empty()) {
            ascii_buckets[compiled[idx].ascii_lower[0]].push_back(idx);
        }
        if (compiled[idx].utf16le_lower.size() >= 2) {
            utf16_buckets[compiled[idx].utf16le_lower[0]].push_back(idx);
        }
    }

    FILE* fp = std::fopen(decompressed_bin_path.c_str(), "rb");
    if (!fp) {
        res.error = "Failed to open decompressed binary for scanning: " + decompressed_bin_path;
        return res;
    }

    FILE* ctx_fp = std::fopen(decompressed_bin_path.c_str(), "rb");

    std::unique_ptr<u8[]> buf(new (std::nothrow) u8[overlap_bytes + kScanChunkBytes]);
    if (!buf) {
        if (ctx_fp) std::fclose(ctx_fp);
        std::fclose(fp);
        res.error = "Out of memory allocating 128 KB scan buffer.";
        return res;
    }

    u64 file_offset_of_buf = 0;
    size_t overlap_in_buf = 0;
    u64 bytes_read_total = 0;

    if (progress_cb) progress_cb(0, total_size, 0);

    while (true) {
        const size_t bytes_read = std::fread(buf.get() + overlap_in_buf, 1, kScanChunkBytes, fp);
        if (bytes_read == 0) {
            if (std::ferror(fp)) {
                if (ctx_fp) std::fclose(ctx_fp);
                std::fclose(fp);
                res.error = "Read error while scanning decompressed binary.";
                return res;
            }
            break;
        }

        const size_t total_in_buf = overlap_in_buf + bytes_read;
        bytes_read_total += bytes_read;

        for (size_t pos = 0; pos < total_in_buf; ++pos) {
            const u8 b_low = asciiLower(buf[pos]);

            // Check ASCII/UTF-8 matches starting at pos
            const auto& a_list = ascii_buckets[b_low];
            for (size_t k_idx : a_list) {
                const auto& pat = compiled[k_idx].ascii_lower;
                const size_t plen = pat.size();
                if (pos + plen > total_in_buf) continue;
                // Deduplicate overlap: match must extend into newly read bytes on chunk > 0
                if (pos + plen <= overlap_in_buf) continue;

                bool match = true;
                for (size_t j = 1; j < plen; ++j) {
                    if (asciiLower(buf[pos + j]) != pat[j]) {
                        match = false;
                        break;
                    }
                }

                if (match) {
                    if (res.matches.size() >= kMaxMatches) {
                        res.truncated = true;
                        break;
                    }
                    const u64 abs_off = file_offset_of_buf + pos;
                    ScanMatch m;
                    m.keyword = compiled[k_idx].raw;
                    m.encoding = MatchEncoding::Ascii;
                    m.offset = abs_off;
                    nso::lookupSegment(nso_layout, abs_off, m.segment_name, m.segment_offset);
                    m.context = extractContext(buf.get(), total_in_buf, file_offset_of_buf,
                                               abs_off, plen, MatchEncoding::Ascii, ctx_fp);
                    res.matches.push_back(std::move(m));
                }
            }

            if (res.truncated) break;

            // Check UTF-16LE matches starting at pos
            const auto& u_list = utf16_buckets[b_low];
            for (size_t k_idx : u_list) {
                const auto& pat = compiled[k_idx].utf16le_lower;
                const size_t plen = pat.size();
                if (pos + plen > total_in_buf) continue;
                if (pos + plen <= overlap_in_buf) continue;
                if (buf[pos + 1] != pat[1]) continue;

                bool match = true;
                for (size_t j = 2; j < plen; j += 2) {
                    if (asciiLower(buf[pos + j]) != pat[j] || buf[pos + j + 1] != pat[j + 1]) {
                        match = false;
                        break;
                    }
                }

                if (match) {
                    if (res.matches.size() >= kMaxMatches) {
                        res.truncated = true;
                        break;
                    }
                    const u64 abs_off = file_offset_of_buf + pos;
                    ScanMatch m;
                    m.keyword = compiled[k_idx].raw;
                    m.encoding = MatchEncoding::Utf16LE;
                    m.offset = abs_off;
                    nso::lookupSegment(nso_layout, abs_off, m.segment_name, m.segment_offset);
                    m.context = extractContext(buf.get(), total_in_buf, file_offset_of_buf,
                                               abs_off, plen, MatchEncoding::Utf16LE, ctx_fp);
                    res.matches.push_back(std::move(m));
                }
            }

            if (res.truncated) break;
        }

        if (progress_cb) {
            progress_cb(bytes_read_total, total_size, res.matches.size());
        }

        if (res.truncated || bytes_read < kScanChunkBytes) {
            break;
        }

        const size_t keep = std::min(overlap_bytes, total_in_buf);
        std::memmove(buf.get(), buf.get() + total_in_buf - keep, keep);
        file_offset_of_buf += (total_in_buf - keep);
        overlap_in_buf = keep;
    }

    if (ctx_fp) std::fclose(ctx_fp);
    std::fclose(fp);

    res.bytes_scanned = bytes_read_total;
    res.success = true;
    return res;
}

bool writeReports(const GameTarget& target,
                  const NsoDecompressResult& nso_layout,
                  const ScanResult& scan_res,
                  const std::string& txt_output_path,
                  const std::string& json_output_path,
                  std::string& out_error) {
    // 1. Write human-readable TXT report
    FILE* txt_fp = std::fopen(txt_output_path.c_str(), "wb");
    if (!txt_fp) {
        out_error = "Failed to open TXT report for writing: " + txt_output_path;
        return false;
    }

    std::fprintf(txt_fp, "========================================================================\n");
    std::fprintf(txt_fp, "TrophyScout - Switch NSO0 Keyword Scan Report\n");
    std::fprintf(txt_fp, "========================================================================\n");
    std::fprintf(txt_fp, "Game Name      : %s\n", target.display_name.c_str());
    std::fprintf(txt_fp, "Game ID / TID  : %s\n", target.id.c_str());
    std::fprintf(txt_fp, "Source Binary  : %s\n", target.resolved_main_path.c_str());
    std::fprintf(txt_fp, "Decompressed   : %s (%llu bytes)\n",
                 nso_layout.output_path.c_str(),
                 static_cast<unsigned long long>(nso_layout.total_decompressed_size));
    std::fprintf(txt_fp, "Build ID       : %s\n", nso_layout.build_id_hex.c_str());
    std::fprintf(txt_fp, "Segments       :\n");
    for (const auto& s : nso_layout.segments) {
        std::fprintf(txt_fp,
                     "  %-8s out=0x%08llX mem=0x%08X size=0x%08X (%u bytes) comp=%s\n",
                     s.name.c_str(),
                     static_cast<unsigned long long>(s.output_offset),
                     s.memory_offset,
                     s.decompressed_size,
                     s.decompressed_size,
                     s.compressed ? "LZ4" : "none");
    }

    std::fprintf(txt_fp, "Keywords       : ");
    for (size_t i = 0; i < scan_res.keywords.size(); ++i) {
        std::fprintf(txt_fp, "%s%s", i ? ", " : "", scan_res.keywords[i].c_str());
    }
    std::fprintf(txt_fp, "\n");
    std::fprintf(txt_fp, "Bytes Scanned  : %llu\n", static_cast<unsigned long long>(scan_res.bytes_scanned));
    std::fprintf(txt_fp, "Total Matches  : %zu%s\n",
                 scan_res.matches.size(),
                 scan_res.truncated ? " (truncated at max match limit)" : "");
    std::fprintf(txt_fp, "========================================================================\n\n");

    for (size_t i = 0; i < scan_res.matches.size(); ++i) {
        const ScanMatch& m = scan_res.matches[i];
        std::fprintf(txt_fp,
                     "[#%zu] Game=%s (%s) | Keyword=\"%s\" | Enc=%s | Offset=0x%08llX | Seg=%s (vaddr=0x%08llX)\n"
                     "      Context: %s\n\n",
                     i + 1,
                     target.display_name.c_str(),
                     target.id.c_str(),
                     m.keyword.c_str(),
                     encodingName(m.encoding),
                     static_cast<unsigned long long>(m.offset),
                     m.segment_name.c_str(),
                     static_cast<unsigned long long>(m.segment_offset),
                     m.context.c_str());
    }

    if (std::fclose(txt_fp) != 0) {
        out_error = "Failed to flush TXT report to SD card: " + txt_output_path;
        return false;
    }

    // 2. Write structured JSON report
    FILE* json_fp = std::fopen(json_output_path.c_str(), "wb");
    if (!json_fp) {
        out_error = "Failed to open JSON report for writing: " + json_output_path;
        return false;
    }

    std::fprintf(json_fp, "{\n");
    std::fprintf(json_fp, "  \"game_name\": \"%s\",\n", jsonEscape(target.display_name).c_str());
    std::fprintf(json_fp, "  \"game_id\": \"%s\",\n", jsonEscape(target.id).c_str());
    std::fprintf(json_fp, "  \"source_binary\": \"%s\",\n", jsonEscape(target.resolved_main_path).c_str());
    std::fprintf(json_fp, "  \"decompressed_binary\": \"%s\",\n", jsonEscape(nso_layout.output_path).c_str());
    std::fprintf(json_fp, "  \"decompressed_size\": %llu,\n",
                 static_cast<unsigned long long>(nso_layout.total_decompressed_size));
    std::fprintf(json_fp, "  \"build_id\": \"%s\",\n", jsonEscape(nso_layout.build_id_hex).c_str());
    std::fprintf(json_fp, "  \"bytes_scanned\": %llu,\n",
                 static_cast<unsigned long long>(scan_res.bytes_scanned));
    std::fprintf(json_fp, "  \"match_count\": %zu,\n", scan_res.matches.size());
    std::fprintf(json_fp, "  \"truncated\": %s,\n", scan_res.truncated ? "true" : "false");

    std::fprintf(json_fp, "  \"segments\": [\n");
    for (size_t i = 0; i < nso_layout.segments.size(); ++i) {
        const auto& s = nso_layout.segments[i];
        std::fprintf(json_fp,
                     "    {\"name\": \"%s\", \"output_offset\": %llu, \"memory_offset\": %u, "
                     "\"compressed_size\": %u, \"decompressed_size\": %u, \"compressed\": %s}%s\n",
                     jsonEscape(s.name).c_str(),
                     static_cast<unsigned long long>(s.output_offset),
                     s.memory_offset,
                     s.compressed_size,
                     s.decompressed_size,
                     s.compressed ? "true" : "false",
                     (i + 1 < nso_layout.segments.size()) ? "," : "");
    }
    std::fprintf(json_fp, "  ],\n");

    std::fprintf(json_fp, "  \"keywords\": [");
    for (size_t i = 0; i < scan_res.keywords.size(); ++i) {
        std::fprintf(json_fp, "%s\"%s\"", i ? ", " : "", jsonEscape(scan_res.keywords[i]).c_str());
    }
    std::fprintf(json_fp, "],\n");

    std::fprintf(json_fp, "  \"matches\": [\n");
    for (size_t i = 0; i < scan_res.matches.size(); ++i) {
        const ScanMatch& m = scan_res.matches[i];
        std::fprintf(json_fp,
                     "    {\"game\": \"%s\", \"game_id\": \"%s\", \"keyword\": \"%s\", "
                     "\"encoding\": \"%s\", \"offset\": %llu, \"offset_hex\": \"0x%08llX\", "
                     "\"segment\": \"%s\", \"segment_offset_hex\": \"0x%08llX\", \"context\": \"%s\"}%s\n",
                     jsonEscape(target.display_name).c_str(),
                     jsonEscape(target.id).c_str(),
                     jsonEscape(m.keyword).c_str(),
                     encodingName(m.encoding),
                     static_cast<unsigned long long>(m.offset),
                     static_cast<unsigned long long>(m.offset),
                     jsonEscape(m.segment_name).c_str(),
                     static_cast<unsigned long long>(m.segment_offset),
                     jsonEscape(m.context).c_str(),
                     (i + 1 < scan_res.matches.size()) ? "," : "");
    }
    std::fprintf(json_fp, "  ]\n");
    std::fprintf(json_fp, "}\n");

    if (std::fclose(json_fp) != 0) {
        out_error = "Failed to flush JSON report to SD card: " + json_output_path;
        return false;
    }

    return true;
}

} // namespace scanner
