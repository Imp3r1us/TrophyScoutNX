#include "nacp_title.h"

#include <zlib.h>

#include <cstdio>
#include <cstring>

namespace nacp {

namespace {

// Inflates `in` into `out` (resized to what came out). window_bits: 15 zlib, -15 raw Deflate.
bool inflateTo(const uint8_t* in, size_t in_size, int window_bits, std::vector<uint8_t>& out) {
    out.assign(kEntrySize * 64, 0);
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, window_bits) != Z_OK) return false;
    zs.next_in = const_cast<Bytef*>(in);
    zs.avail_in = static_cast<uInt>(in_size);
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    const int rc = inflate(&zs, Z_FINISH);
    const size_t produced = zs.total_out;
    inflateEnd(&zs);
    // Z_BUF_ERROR with input left over is fine when DataSize was too generous (the area's zero padding).
    if (rc != Z_STREAM_END || produced == 0 || produced % kEntrySize != 0) return false;
    out.resize(produced);
    return true;
}

} // namespace

bool titleEntries(const uint8_t* nacp, size_t size, std::vector<uint8_t>& entries, std::string& diag) {
    entries.clear();
    if (size < kFormatOffset + 1) {
        diag = "control data too short";
        return false;
    }
    const uint8_t format = nacp[kFormatOffset];
    if (format == 0) {
        diag = "titles format 0";
        entries.assign(nacp, nacp + kTitleArea);
        return true;
    }
    char buf[96];
    if (format != 1) {
        std::snprintf(buf, sizeof(buf), "unknown titles format %u", format);
        diag = buf;
        return false;
    }
    const size_t data_size = static_cast<size_t>(nacp[0] | (nacp[1] << 8));
    const size_t whole = kTitleArea - 2;
    const size_t lens[2] = {data_size > 0 && data_size <= whole ? data_size : whole, whole};
    const int bits[2] = {15, -15};
    for (size_t li = 0; li < 2; ++li) {
        for (int b : bits) {
            if (inflateTo(nacp + 2, lens[li], b, entries)) {
                std::snprintf(buf, sizeof(buf), "titles format 1 (%s, DataSize 0x%zX): %zu entries",
                              b > 0 ? "zlib" : "raw deflate", data_size, entries.size() / kEntrySize);
                diag = buf;
                return true;
            }
        }
        if (lens[0] == lens[1]) break;
    }
    entries.clear();
    std::snprintf(buf, sizeof(buf), "titles format 1, DataSize 0x%zX: doesn't inflate (first bytes %02X %02X)",
                  data_size, nacp[2], nacp[3]);
    diag = buf;
    return false;
}

bool validName(const char* p, size_t max) {
    size_t n = 0;
    while (n < max && p[n]) ++n;
    if (n == 0) return false;
    for (size_t i = 0; i < n;) {
        const uint8_t c = static_cast<uint8_t>(p[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (len == 0 || i + len > n) return false;
        if (len == 1 && c < 0x20) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((static_cast<uint8_t>(p[i + k]) & 0xC0) != 0x80) return false;
        }
        i += len;
    }
    return true;
}

} // namespace nacp
