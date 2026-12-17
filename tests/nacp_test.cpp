// NACP title entries: plain (format 0) and [21.0.0+] Deflate-compressed (format 1) title areas.
#include "nacp_title.h"

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
#define NCHECK(c)                                                         \
    do {                                                                  \
        if (!(c)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);      \
            ++g_fail;                                                     \
        }                                                                 \
    } while (0)

// `count` entries, names given for some indices.
std::vector<uint8_t> titles(size_t count, const std::vector<std::pair<size_t, std::string>>& names) {
    std::vector<uint8_t> t(count * nacp::kEntrySize, 0);
    for (const auto& n : names) {
        std::memcpy(&t[n.first * nacp::kEntrySize], n.second.data(), n.second.size());
        std::memcpy(&t[n.first * nacp::kEntrySize + 0x200], "Publisher", 9);
    }
    return t;
}

std::vector<uint8_t> deflateOf(const std::vector<uint8_t>& in, int window_bits) {
    std::vector<uint8_t> out(in.size() + 1024);
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    deflateInit2(&zs, 9, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY);
    zs.next_in = const_cast<Bytef*>(in.data());
    zs.avail_in = static_cast<uInt>(in.size());
    zs.next_out = out.data();
    zs.avail_out = static_cast<uInt>(out.size());
    deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

std::vector<uint8_t> nacpWith(const std::vector<uint8_t>& area, uint8_t format, int data_size) {
    std::vector<uint8_t> n(nacp::kNacpSize, 0);
    if (format == 0) {
        std::memcpy(n.data(), area.data(), area.size());
    } else {
        n[0] = static_cast<uint8_t>(data_size & 0xFF);
        n[1] = static_cast<uint8_t>(data_size >> 8);
        std::memcpy(&n[2], area.data(), area.size());
    }
    n[nacp::kFormatOffset] = format;
    return n;
}

std::string nameAt(const std::vector<uint8_t>& e, size_t i) {
    return std::string(reinterpret_cast<const char*>(&e[i * nacp::kEntrySize]));
}

} // namespace

int runNacpTests() {
    std::vector<uint8_t> e;
    std::string diag;

    // Format 0: the 16 entries as they are.
    {
        const auto n = nacpWith(titles(16, {{0, "Plain Game"}}), 0, 0);
        NCHECK(nacp::titleEntries(n.data(), n.size(), e, diag));
        NCHECK(e.size() == 16 * nacp::kEntrySize);
        NCHECK(nameAt(e, 0) == "Plain Game");
    }
    // Format 1, zlib stream, DataSize = compressed size; 18 entries, Thai (17) the only name.
    {
        const auto plain = titles(18, {{1, "Graveyard Keeper 2"}, {17, "\xE0\xB8\x81 Thai"}});
        const auto z = deflateOf(plain, 15);
        const auto n = nacpWith(z, 1, static_cast<int>(z.size()));
        NCHECK(nacp::titleEntries(n.data(), n.size(), e, diag));
        NCHECK(e.size() == 18 * nacp::kEntrySize);
        NCHECK(nameAt(e, 1) == "Graveyard Keeper 2");
        NCHECK(nacp::validName(reinterpret_cast<const char*>(&e[17 * nacp::kEntrySize]), 0x200));
        NCHECK(diag.find("zlib") != std::string::npos && diag.find("18 entries") != std::string::npos);
    }
    // Format 1, raw Deflate, DataSize = the decompressed size (too big to be the input): whole area tried.
    {
        const auto plain = titles(18, {{0, "Raw Game"}});
        const auto r = deflateOf(plain, -15);
        const auto n = nacpWith(r, 1, static_cast<int>(plain.size()));
        NCHECK(nacp::titleEntries(n.data(), n.size(), e, diag));
        NCHECK(nameAt(e, 0) == "Raw Game");
        NCHECK(diag.find("raw deflate") != std::string::npos);
    }
    // Format 1 that isn't Deflate, and an unknown format: refused with a reason.
    {
        std::vector<uint8_t> junk(0x100);
        for (size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<uint8_t>(i * 37 + 11);
        const auto n = nacpWith(junk, 1, 0x100);
        NCHECK(!nacp::titleEntries(n.data(), n.size(), e, diag));
        NCHECK(diag.find("doesn't inflate") != std::string::npos);
        auto m = nacpWith(titles(16, {}), 0, 0);
        m[nacp::kFormatOffset] = 7;
        NCHECK(!nacp::titleEntries(m.data(), m.size(), e, diag));
        NCHECK(diag.find("unknown titles format 7") != std::string::npos);
    }
    std::printf(g_fail ? "nacp: %d FAILURE(S)\n" : "nacp: all checks passed\n", g_fail);
    return g_fail;
}

int main() { return runNacpTests() ? 1 : 0; }
