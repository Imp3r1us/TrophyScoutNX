// Builds encrypted program NCAs laid out like Nintendo's (XTS header, CTR ExeFS section with a PFS0) with
// DUMMY keys, and checks nca::extractExefsFile gets "main" back by every key path.
#include "crypto.h"
#include "keys.h"
#include "nca.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace crypto {
void aesEcbEncryptBlock(const u8 key[16], const u8 in[16], u8 out[16]);
void aesXtsEncrypt(const u8 key[32], u8* data, size_t size, u64 first_sector, size_t sector_size);
}

namespace {

int g_fail = 0;
#define NCHECK(c)                                                         \
    do {                                                                  \
        if (!(c)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);      \
            ++g_fail;                                                     \
        }                                                                 \
    } while (0)

void w32(u8* p, u32 v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<u8>(v >> (8 * i));
}
void w64(u8* p, u64 v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<u8>(v >> (8 * i));
}

void fill(u8* k, size_t n, u8 seed) {
    for (size_t i = 0; i < n; ++i) k[i] = static_cast<u8>(seed + i * 7);
}

KeySet dummyKeys() {
    KeySet ks;
    fill(ks.header_key, 32, 0x10);
    ks.has_header_key = true;
    fill(ks.key_area_key_application[2].data(), 16, 0x40);
    ks.has_key_area_key_application[2] = true;
    fill(ks.titlekek[2].data(), 16, 0x70);
    ks.has_titlekek[2] = true;
    return ks;
}

// rights: all zero -> key area. Returns the NCA; ctr_key is the section key used.
std::vector<u8> buildNca(const KeySet& ks, const std::vector<u8>& main_bytes, const u8 rights[16], const u8 ctr_key[16]) {
    // PFS0: "main.npdm" then "main".
    const std::vector<u8> npdm(0x40, 0xAB);
    const char strtab[] = "main.npdm\0main\0\0";   // 16 bytes
    std::vector<u8> pfs(0x10 + 2 * 0x18 + 16);
    std::memcpy(pfs.data(), "PFS0", 4);
    w32(&pfs[4], 2);
    w32(&pfs[8], 16);
    w64(&pfs[0x10], 0);
    w64(&pfs[0x18], npdm.size());
    w32(&pfs[0x20], 0);
    w64(&pfs[0x28], npdm.size());
    w64(&pfs[0x30], main_bytes.size());
    w32(&pfs[0x38], 10);
    std::memcpy(&pfs[0x40], strtab, 16);
    pfs.insert(pfs.end(), npdm.begin(), npdm.end());
    pfs.insert(pfs.end(), main_bytes.begin(), main_bytes.end());

    const u64 sec_start = 0xC00;
    const u64 pfs_off = 0x200;   // a fake hash table first
    std::vector<u8> section(pfs_off, 0x5A);
    section.insert(section.end(), pfs.begin(), pfs.end());
    section.resize((section.size() + 0x1FF) & ~static_cast<size_t>(0x1FF), 0);

    std::vector<u8> nca(sec_start + section.size(), 0);
    u8* h = nca.data();
    std::memcpy(h + 0x200, "NCA3", 4);
    h[0x205] = 0;          // program
    h[0x206] = 0;          // old key generation
    h[0x207] = 0;          // application key area key
    h[0x220] = 3;          // key generation 3 -> keys _02
    w64(h + 0x208, nca.size());
    std::memcpy(h + 0x230, rights, 16);
    w32(h + 0x240, static_cast<u32>(sec_start / 0x200));
    w32(h + 0x244, static_cast<u32>(nca.size() / 0x200));
    // Key area: entry 2 is the CTR key, encrypted with key_area_key_application_02.
    crypto::aesEcbEncryptBlock(ks.key_area_key_application[2].data(), ctr_key, h + 0x300 + 0x20);
    u8* fsh = h + 0x400;
    fsh[0] = 2;
    fsh[2] = 1;            // PFS0
    fsh[3] = 2;            // HierarchicalSha256
    fsh[4] = 3;            // CTR
    w64(fsh + 0x8 + 0x30, 0);              // hash table offset
    w64(fsh + 0x8 + 0x38, pfs_off);        // pfs0 offset (fsh + 0x40)
    w64(fsh + 0x8 + 0x40, pfs.size());     // pfs0 size   (fsh + 0x48)
    const u8 section_ctr[8] = {0x01, 0x00, 0x00, 0x00, 0x77, 0x66, 0x55, 0x44};
    std::memcpy(fsh + 0x140, section_ctr, 8);

    // Encrypt the section: counter = reversed section_ctr || big-endian (offset >> 4).
    u8 iv[16];
    for (int j = 0; j < 8; ++j) iv[j] = section_ctr[7 - j];
    u64 c = sec_start >> 4;
    for (int i = 15; i >= 8; --i) {
        iv[i] = static_cast<u8>(c & 0xFF);
        c >>= 8;
    }
    crypto::aesCtrCrypt(ctr_key, iv, section.data(), section.size());
    std::memcpy(nca.data() + sec_start, section.data(), section.size());

    crypto::aesXtsEncrypt(ks.header_key, nca.data(), 0xC00, 0, 0x200);
    return nca;
}

bool extract(const std::vector<u8>& nca, const KeySet& ks, const nca::TicketLookup& tik, std::vector<u8>& out,
             std::string& why) {
    nca::Source src;
    src.size = nca.size();
    src.read = [&](u64 off, void* buf, size_t n) {
        if (off + n > nca.size()) return false;
        std::memcpy(buf, nca.data() + off, n);
        return true;
    };
    out.clear();
    u64 size = 0;
    return nca::extractExefsFile(src, ks, tik, "main",
                                 [&](const u8* d, size_t n) {
                                     out.insert(out.end(), d, d + n);
                                     return true;
                                 },
                                 size, why) && size == out.size();
}

} // namespace

int runNcaTests() {
    // FIPS-197 C.1
    {
        u8 key[16], pt[16], ct[16], back[16];
        for (int i = 0; i < 16; ++i) key[i] = static_cast<u8>(i), pt[i] = static_cast<u8>(i * 0x11);
        const u8 expect[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                               0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
        crypto::aesEcbEncryptBlock(key, pt, ct);
        NCHECK(std::memcmp(ct, expect, 16) == 0);
        crypto::aesEcbDecryptBlock(key, ct, back);
        NCHECK(std::memcmp(back, pt, 16) == 0);
    }

    // keys parsing
    {
        KeySet ks;
        keys::parseText("# comment\r\nheader_key = " + std::string(64, 'a') +
                            "\nkey_area_key_application_0a = " + std::string(32, '1') +
                            "\nTITLEKEK_02=" + std::string(32, 'F') +
                            "\n0100000000001000000000000000000a = " + std::string(32, '2') + "\nbad = zz\n",
                        ks);
        NCHECK(ks.has_header_key && ks.header_key[0] == 0xAA);
        NCHECK(ks.has_key_area_key_application[10] && ks.key_area_key_application[10][0] == 0x11);
        NCHECK(ks.has_titlekek[2] && ks.titlekek[2][15] == 0xFF);
        NCHECK(ks.title_keys.count("0100000000001000000000000000000a") == 1);
    }

    std::vector<u8> main_bytes(70000);
    for (size_t i = 0; i < main_bytes.size(); ++i) main_bytes[i] = static_cast<u8>(i * 31 + 3);
    std::memcpy(main_bytes.data(), "NSO0", 4);
    const KeySet ks = dummyKeys();
    u8 ctr_key[16];
    fill(ctr_key, 16, 0xC0);
    std::vector<u8> out;
    std::string why;

    // 1. No rights id: key area.
    {
        const u8 none[16] = {};
        const auto nca = buildNca(ks, main_bytes, none, ctr_key);
        NCHECK(extract(nca, ks, nullptr, out, why));
        NCHECK(out == main_bytes);
        if (out != main_bytes) std::printf("  key area: %s\n", why.c_str());

        KeySet wrong = ks;
        wrong.header_key[0] ^= 1;
        NCHECK(!extract(nca, wrong, nullptr, out, why));
        NCHECK(why.find("NCA3") != std::string::npos);

        KeySet missing = ks;
        missing.has_key_area_key_application[2] = false;
        NCHECK(!extract(nca, missing, nullptr, out, why));
        NCHECK(why.find("key_area_key_application_02") != std::string::npos);
    }

    // 2. Rights id: title.keys, then the ticket (title key encrypted with titlekek_02).
    {
        u8 rights[16];
        fill(rights, 16, 0x01);
        const auto nca = buildNca(ks, main_bytes, rights, ctr_key);

        KeySet with_tk = ks;
        Key16 tk;
        std::memcpy(tk.data(), ctr_key, 16);
        with_tk.title_keys[keys::hexOf(rights, 16)] = tk;
        NCHECK(extract(nca, with_tk, nullptr, out, why));
        NCHECK(out == main_bytes);

        u8 enc[16];
        crypto::aesEcbEncryptBlock(ks.titlekek[2].data(), ctr_key, enc);
        nca::TicketLookup tik = [&](const u8 rid[16], u8 out_key[16], std::string&) {
            if (std::memcmp(rid, rights, 16) != 0) return false;
            std::memcpy(out_key, enc, 16);
            return true;
        };
        NCHECK(extract(nca, ks, tik, out, why));
        NCHECK(out == main_bytes);

        nca::TicketLookup none = [](const u8*, u8*, std::string& w) {
            w = "personalized ticket";
            return false;
        };
        NCHECK(!extract(nca, ks, none, out, why));
        NCHECK(why.find("title.keys") != std::string::npos);
    }

    std::printf(g_fail ? "nca: %d FAILURE(S)\n" : "nca: all checks passed\n", g_fail);
    return g_fail;
}
