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
             std::string& why, std::string* log = nullptr) {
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
                                 size, why, nullptr, [&](const std::string& s) {
                                     if (log) *log += s + "\n";
                                 }) && size == out.size();
}

// --- BKTR: an update's RomFS patch over the base game's ---

void ctrAt(const u8 key[16], const u8 upper[8], u64 abs, u8* data, size_t n) {
    u8 iv[16];
    std::memcpy(iv, upper, 8);
    u64 c = abs >> 4;
    for (int i = 15; i >= 8; --i) {
        iv[i] = static_cast<u8>(c & 0xFF);
        c >>= 8;
    }
    crypto::aesCtrCrypt(key, iv, data, n);
}

// An NCA with one section at 0xC00 (already encrypted) and its fs header.
std::vector<u8> wrapNca(const KeySet& ks, const u8 ctr_key[16], const std::vector<u8>& section, const u8 fsh_in[0x200]) {
    const u64 sec_start = 0xC00;
    std::vector<u8> nca(sec_start + section.size(), 0);
    u8* h = nca.data();
    std::memcpy(h + 0x200, "NCA3", 4);
    h[0x205] = 0;
    h[0x220] = 3;
    w64(h + 0x208, nca.size());
    w32(h + 0x240, static_cast<u32>(sec_start / 0x200));
    w32(h + 0x244, static_cast<u32>(nca.size() / 0x200));
    crypto::aesEcbEncryptBlock(ks.key_area_key_application[2].data(), ctr_key, h + 0x300 + 0x20);
    std::memcpy(h + 0x400, fsh_in, 0x200);
    std::memcpy(nca.data() + sec_start, section.data(), section.size());
    crypto::aesXtsEncrypt(ks.header_key, nca.data(), 0xC00, 0, 0x200);
    return nca;
}

void ivfc(u8* fsh, u64 level_off, u64 level_size) {
    fsh[2] = 0;   // RomFS
    fsh[3] = 3;   // IVFC
    std::memcpy(fsh + 0x8, "IVFC", 4);
    w64(fsh + 0x90, level_off);
    w64(fsh + 0x98, level_size);
}

// Bucket tree table: an L1 node (one entry set), then the entry set.
std::vector<u8> bucketTable(const std::vector<u8>& entries, size_t entry_size, u64 end_offset) {
    const u32 count = static_cast<u32>(entries.size() / entry_size);
    std::vector<u8> t(0x8000, 0);
    w32(&t[0], 0);
    w32(&t[4], 1);
    w64(&t[8], end_offset);
    w64(&t[0x10], 0);
    w32(&t[0x4000], 0);
    w32(&t[0x4004], count);
    w64(&t[0x4008], end_offset);
    std::memcpy(&t[0x4010], entries.data(), entries.size());
    return t;
}

nca::Source sourceOf(const std::vector<u8>& v) {
    nca::Source s;
    s.size = v.size();
    s.read = [&v](u64 off, void* buf, size_t n) {
        if (off + n > v.size()) return false;
        std::memcpy(buf, v.data() + off, n);
        return true;
    };
    return s;
}

int bktrTests(const KeySet& ks) {
    int fails_before = g_fail;
    u8 base_key[16], upd_key[16];
    fill(base_key, 16, 0x21);
    fill(upd_key, 16, 0x93);
    const u64 kSec = 0xC00;

    // Base section: junk (hash levels) then the RomFS data at 0x400.
    const u64 level_off = 0x400, level_size = 0xC000;
    std::vector<u8> base_plain(level_off + level_size);
    for (size_t i = 0; i < base_plain.size(); ++i) base_plain[i] = static_cast<u8>(i * 13 + (i >> 8));
    u8 base_fsh[0x200] = {};
    ivfc(base_fsh, level_off, level_size);
    base_fsh[4] = 3;
    const u8 base_upper_le[8] = {0x02, 0, 0, 0, 0x11, 0x22, 0x33, 0x44};
    std::memcpy(base_fsh + 0x140, base_upper_le, 8);
    u8 base_upper[8];
    for (int j = 0; j < 8; ++j) base_upper[j] = base_upper_le[7 - j];
    std::vector<u8> base_sec = base_plain;
    ctrAt(base_key, base_upper, kSec, base_sec.data(), base_sec.size());
    const auto base_nca = wrapNca(ks, base_key, base_sec, base_fsh);

    // The update's virtual section: the base with 0x5000..0x5800 and 0x9000..0x9400 replaced, and
    // 0xA000..0xB000 moved from the base's 0x1000.
    const u64 vsize = base_plain.size();
    std::vector<u8> expect = base_plain;
    std::vector<u8> patch(0x1000);
    for (size_t i = 0; i < patch.size(); ++i) patch[i] = static_cast<u8>(0xA5 ^ (i * 7));
    std::memcpy(&expect[0x5000], patch.data(), 0x800);
    std::memcpy(&expect[0x9000], patch.data() + 0x800, 0x400);
    std::memcpy(&expect[0xA000], &base_plain[0x1000], 0x1000);

    std::vector<u8> ind;
    auto addInd = [&](u64 v, u64 p, u32 storage) {
        u8 e[0x14] = {};
        w64(e, v);
        w64(e + 8, p);
        w32(e + 0x10, storage);
        ind.insert(ind.end(), e, e + 0x14);
    };
    addInd(0, 0, 0);
    addInd(0x5000, 0x0, 1);
    addInd(0x5800, 0x5800, 0);
    addInd(0x9000, 0x800, 1);
    addInd(0x9400, 0x9400, 0);
    addInd(0xA000, 0x1000, 0);
    addInd(0xB000, 0xB000, 0);

    // Update section: patch data at 0, relocation table at 0x4000, subsection table after it.
    const u64 ind_off = 0x4000;
    const std::vector<u8> ind_table = bucketTable(ind, 0x14, vsize);
    const u64 ctr_off = ind_off + ind_table.size();
    std::vector<u8> ctrex;
    auto addCtr = [&](u64 off, u8 plain_flag, u32 gen) {
        u8 e[0x10] = {};
        w64(e, off);
        e[8] = plain_flag;
        w32(e + 0xC, gen);
        ctrex.insert(ctrex.end(), e, e + 0x10);
    };
    addCtr(0, 0, 5);           // patch data, generation 5
    addCtr(0x400, 0, 9);       // rest of the patch data and the relocation table, generation 9
    addCtr(0xC00, 1, 0);       // a stretch stored in the clear
    addCtr(0x1000, 0, 9);
    const std::vector<u8> ctr_table = bucketTable(ctrex, 0x10, ctr_off);

    std::vector<u8> upd_plain(ctr_off + ctr_table.size(), 0);
    std::memcpy(&upd_plain[0], patch.data(), patch.size());
    std::memcpy(&upd_plain[ind_off], ind_table.data(), ind_table.size());
    std::memcpy(&upd_plain[ctr_off], ctr_table.data(), ctr_table.size());
    u8 upd_fsh[0x200] = {};
    ivfc(upd_fsh, level_off, level_size);
    upd_fsh[4] = 4;   // AesCtrEx (BKTR)
    w64(upd_fsh + 0x100, ind_off);
    w64(upd_fsh + 0x108, ind_table.size());
    std::memcpy(upd_fsh + 0x110, "BKTR", 4);
    w32(upd_fsh + 0x114, 1);
    w32(upd_fsh + 0x118, static_cast<u32>(ind.size() / 0x14));
    w64(upd_fsh + 0x120, ctr_off);
    w64(upd_fsh + 0x128, ctr_table.size());
    std::memcpy(upd_fsh + 0x130, "BKTR", 4);
    w32(upd_fsh + 0x134, 1);
    w32(upd_fsh + 0x138, static_cast<u32>(ctrex.size() / 0x10));
    const u8 upd_upper_le[8] = {0x03, 0, 0, 0, 0x55, 0x66, 0x77, 0x08};   // generation 3, secure value
    std::memcpy(upd_fsh + 0x140, upd_upper_le, 8);
    u8 upd_upper[8];
    for (int j = 0; j < 8; ++j) upd_upper[j] = upd_upper_le[7 - j];

    std::vector<u8> upd_sec = upd_plain;
    // Subsections: each its generation in counter bytes 4..7; the subsection table with the section's own.
    for (size_t k = 0; k < ctrex.size() / 0x10; ++k) {
        const u8* e = &ctrex[k * 0x10];
        u64 a = 0, b = 0;
        for (int i = 7; i >= 0; --i) a = (a << 8) | e[i];
        if (k + 1 < ctrex.size() / 0x10) {
            for (int i = 7; i >= 0; --i) b = (b << 8) | ctrex[(k + 1) * 0x10 + i];
        } else {
            b = ctr_off;
        }
        if (e[8]) continue;
        u8 up[8];
        std::memcpy(up, upd_upper, 4);
        const u32 gen = static_cast<u32>(e[0xC] | (e[0xD] << 8) | (e[0xE] << 16) | (e[0xF] << 24));
        for (int i = 0; i < 4; ++i) up[4 + i] = static_cast<u8>(gen >> (24 - 8 * i));
        ctrAt(upd_key, up, kSec + a, &upd_sec[a], static_cast<size_t>(b - a));
    }
    ctrAt(upd_key, upd_upper, kSec + ctr_off, &upd_sec[ctr_off], ctr_table.size());
    const auto upd_nca = wrapNca(ks, upd_key, upd_sec, upd_fsh);

    // Base alone still works, and refuses the update's section.
    nca::Source view;
    std::string why;
    const nca::Source bsrc = sourceOf(base_nca), usrc = sourceOf(upd_nca);
    NCHECK(nca::openRomfs(bsrc, ks, nullptr, view, why));
    NCHECK(!nca::openRomfs(usrc, ks, nullptr, view, why));

    NCHECK(nca::openPatchedRomfs(bsrc, usrc, ks, nullptr, view, why));
    if (!why.empty()) std::printf("  bktr: %s\n", why.c_str());
    NCHECK(view.size == level_size);
    std::vector<u8> got(static_cast<size_t>(level_size));
    NCHECK(view.read && view.read(0, got.data(), got.size()));
    NCHECK(std::memcmp(got.data(), &expect[level_off], got.size()) == 0);
    // Reads across relocation and subsection boundaries, unaligned.
    u8 small[0x123];
    NCHECK(view.read(0x5000 - level_off - 7, small, sizeof(small)));
    NCHECK(std::memcmp(small, &expect[0x5000 - 7], sizeof(small)) == 0);
    NCHECK(view.read(0xA000 - level_off - 0x51, small, sizeof(small)));
    NCHECK(std::memcmp(small, &expect[0xA000 - 0x51], sizeof(small)) == 0);
    // Wrong update key: refused, not garbage.
    KeySet wrong = ks;
    wrong.key_area_key_application[2][0] ^= 1;
    NCHECK(!nca::openPatchedRomfs(bsrc, usrc, wrong, nullptr, view, why));
    return g_fail - fails_before;
}


// --- Compressed RomFS ([12.0.0+]: a bucket tree of LZ4 / zero / stored blocks over the IVFC data level) ---

// A valid LZ4 block: `lit` literals, then a run of `run` copies of the last literal, then 8 literals.
std::vector<u8> lz4Block(const std::vector<u8>& lit, size_t run, const std::vector<u8>& tail, std::vector<u8>& plain) {
    std::vector<u8> o;
    auto len = [&](size_t v) {
        while (v >= 255) { o.push_back(255); v -= 255; }
        o.push_back(static_cast<u8>(v));
    };
    const size_t ml = run - 4;
    o.push_back(static_cast<u8>(((lit.size() >= 15 ? 15 : lit.size()) << 4) | (ml >= 15 ? 15 : ml)));
    if (lit.size() >= 15) len(lit.size() - 15);
    o.insert(o.end(), lit.begin(), lit.end());
    o.push_back(1);
    o.push_back(0);
    if (ml >= 15) len(ml - 15);
    o.push_back(static_cast<u8>((tail.size() >= 15 ? 15 : tail.size()) << 4));
    if (tail.size() >= 15) len(tail.size() - 15);
    o.insert(o.end(), tail.begin(), tail.end());
    plain = lit;
    plain.insert(plain.end(), run, lit.back());
    plain.insert(plain.end(), tail.begin(), tail.end());
    return o;
}

// The compressed data level: blocks, then the table. `expect` gets the decompressed view.
std::vector<u8> compressedLevel(u8 fsh[0x200], std::vector<u8>& expect) {
    std::vector<u8> level, ent;
    expect.clear();
    auto add = [&](u8 type, const std::vector<u8>& stored, const std::vector<u8>& plain) {
        u8 e[0x18] = {};
        w64(e, expect.size());
        w64(e + 8, level.size());
        e[0x10] = type;
        w32(e + 0x14, static_cast<u32>(stored.size()));
        ent.insert(ent.end(), e, e + 0x18);
        level.insert(level.end(), stored.begin(), stored.end());
        while (level.size() % 0x10) level.push_back(0xEE);
        expect.insert(expect.end(), plain.begin(), plain.end());
    };
    std::vector<u8> lit(0x123), tail(8, 0x42), plain;
    for (size_t i = 0; i < lit.size(); ++i) lit[i] = static_cast<u8>(i * 5 + 1);
    add(3, lz4Block(lit, 0x2EDD, tail, plain), plain);                  // 0x3000 bytes from ~0x140
    add(1, {}, std::vector<u8>(0x1000, 0));                              // zeros
    std::vector<u8> raw(0x1000);
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<u8>(0x80 ^ (i * 3));
    add(0, raw, raw);                                                    // stored
    std::vector<u8> lit2(20);
    for (size_t i = 0; i < lit2.size(); ++i) lit2[i] = static_cast<u8>(0xC0 + i);
    add(3, lz4Block(lit2, 0x1FDC, tail, plain), plain);                  // 0x2000 bytes
    const u64 table_off = level.size();
    const auto table = bucketTable(ent, 0x18, expect.size());
    level.insert(level.end(), table.begin(), table.end());
    w64(fsh + 0x178, table_off);
    w64(fsh + 0x180, table.size());
    std::memcpy(fsh + 0x188, "BKTR", 4);
    w32(fsh + 0x18C, 1);
    w32(fsh + 0x190, static_cast<u32>(ent.size() / 0x18));
    return level;
}

int compressedTests(const KeySet& ks) {
    int fails_before = g_fail;
    u8 key[16];
    fill(key, 16, 0x37);
    const u64 kSec = 0xC00, level_off = 0x400;
    const u8 upper_le[8] = {0x01, 0, 0, 0, 0x10, 0x20, 0x30, 0x40};
    u8 upper[8];
    for (int j = 0; j < 8; ++j) upper[j] = upper_le[7 - j];

    // 1. A base game with a compressed RomFS.
    u8 fsh[0x200] = {};
    std::vector<u8> expect;
    const auto level = compressedLevel(fsh, expect);
    ivfc(fsh, level_off, level.size());
    fsh[4] = 3;
    std::memcpy(fsh + 0x140, upper_le, 8);
    std::vector<u8> sec(level_off, 0x5A);
    sec.insert(sec.end(), level.begin(), level.end());
    sec.resize((sec.size() + 0x1FF) & ~static_cast<size_t>(0x1FF), 0);
    ctrAt(key, upper, kSec, sec.data(), sec.size());
    const auto nca_bytes = wrapNca(ks, key, sec, fsh);
    const nca::Source src = sourceOf(nca_bytes);

    nca::Source view;
    std::string why;
    std::string logged;
    NCHECK(nca::openRomfs(src, ks, nullptr, view, why, [&](const std::string& l) { logged += l + "\n"; }));
    if (!why.empty()) std::printf("  compressed: %s\n", why.c_str());
    NCHECK(view.size == expect.size());
    NCHECK(logged.find("2 LZ4 blocks, 1 stored, 1 zero") != std::string::npos);
    std::vector<u8> got(expect.size());
    NCHECK(view.read && view.read(0, got.data(), got.size()));
    NCHECK(got == expect);
    // Unaligned reads across block boundaries (LZ4 -> zeros -> stored -> LZ4), and one past the end.
    u8 small[0x1801];
    NCHECK(view.read(0x2FF0, small, sizeof(small)));
    NCHECK(std::memcmp(small, &expect[0x2FF0], sizeof(small)) == 0);
    NCHECK(view.read(0x4FFF, small, 0x20));
    NCHECK(std::memcmp(small, &expect[0x4FFF], 0x20) == 0);
    NCHECK(!view.read(expect.size() - 4, small, 8));

    // An unknown block type is refused at open, not read as garbage.
    {
        u8 bad[0x200];
        std::memcpy(bad, fsh, sizeof(bad));
        std::vector<u8> lv = level;
        // First entry's type byte: table at fsh 0x178, entries after the 0x4000 node and the 0x10 set header.
        u64 table_off = 0;
        for (int i = 7; i >= 0; --i) table_off = (table_off << 8) | fsh[0x178 + i];
        lv[table_off + 0x4010 + 0x10] = 2;
        std::vector<u8> s2(level_off, 0x5A);
        s2.insert(s2.end(), lv.begin(), lv.end());
        s2.resize((s2.size() + 0x1FF) & ~static_cast<size_t>(0x1FF), 0);
        ctrAt(key, upper, kSec, s2.data(), s2.size());
        const auto n2 = wrapNca(ks, key, s2, bad);
        NCHECK(!nca::openRomfs(sourceOf(n2), ks, nullptr, view, why));
        NCHECK(why.find("unknown type 2") != std::string::npos);
    }

    // 2. An update over BKTR whose own section is compressed: the patched data level is the compressed stream
    //    (relocated from the patch), and the base game's compression flag no longer refuses it.
    {
        std::vector<u8> base_plain(level_off + 0x1000, 0x77);
        u8 bfsh[0x200] = {};
        ivfc(bfsh, level_off, 0x1000);
        bfsh[4] = 3;
        std::memcpy(bfsh + 0x140, upper_le, 8);
        w64(bfsh + 0x180, 0x4000);   // compressed base: ignored under BKTR (relocations point at its raw data)
        std::memcpy(bfsh + 0x188, "BKTR", 4);
        std::vector<u8> bsec = base_plain;
        ctrAt(key, upper, kSec, bsec.data(), bsec.size());
        const auto base_nca = wrapNca(ks, key, bsec, bfsh);

        u8 ufsh[0x200] = {};
        std::vector<u8> uexpect;
        const auto ulevel = compressedLevel(ufsh, uexpect);
        const u64 lsize = ulevel.size();
        ivfc(ufsh, level_off, lsize);
        ufsh[4] = 4;
        std::vector<u8> ind;
        auto addInd = [&](u64 v, u64 p, u32 storage) {
            u8 e[0x14] = {};
            w64(e, v);
            w64(e + 8, p);
            w32(e + 0x10, storage);
            ind.insert(ind.end(), e, e + 0x14);
        };
        addInd(0, 0, 0);
        addInd(level_off, 0, 1);
        const u64 data_size = (lsize + 0xF) & ~static_cast<u64>(0xF);
        const u64 ind_off = data_size;
        const auto ind_table = bucketTable(ind, 0x14, level_off + lsize);
        const u64 ctr_off = ind_off + ind_table.size();
        u8 c[0x10] = {};
        w64(c, 0);
        c[8] = 1;   // stored in the clear
        const auto ctr_table = bucketTable(std::vector<u8>(c, c + 0x10), 0x10, ctr_off);
        std::vector<u8> usec(ctr_off + ctr_table.size(), 0);
        std::memcpy(usec.data(), ulevel.data(), ulevel.size());
        std::memcpy(&usec[ind_off], ind_table.data(), ind_table.size());
        std::memcpy(&usec[ctr_off], ctr_table.data(), ctr_table.size());
        w64(ufsh + 0x100, ind_off);
        w64(ufsh + 0x108, ind_table.size());
        std::memcpy(ufsh + 0x110, "BKTR", 4);
        w32(ufsh + 0x114, 1);
        w32(ufsh + 0x118, 2);
        w64(ufsh + 0x120, ctr_off);
        w64(ufsh + 0x128, ctr_table.size());
        std::memcpy(ufsh + 0x130, "BKTR", 4);
        w32(ufsh + 0x134, 1);
        w32(ufsh + 0x138, 1);
        std::memcpy(ufsh + 0x140, upper_le, 8);
        ctrAt(key, upper, kSec + ctr_off, &usec[ctr_off], ctr_table.size());
        usec.resize((usec.size() + 0x1FF) & ~static_cast<size_t>(0x1FF), 0);
        const auto upd_nca = wrapNca(ks, key, usec, ufsh);

        NCHECK(nca::openPatchedRomfs(sourceOf(base_nca), sourceOf(upd_nca), ks, nullptr, view, why));
        if (!why.empty()) std::printf("  compressed bktr: %s\n", why.c_str());
        NCHECK(view.size == uexpect.size());
        std::vector<u8> g2(uexpect.size());
        NCHECK(view.read && view.read(0, g2.data(), g2.size()));
        NCHECK(g2 == uexpect);
    }
    return g_fail - fails_before;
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

        // Lockpick_RCM / hactool title.keys: the key encrypted with titlekek_02, like the ticket's field. Before,
        // this value was used as the section key itself, so a complete title.keys broke every game.
        KeySet lockpick = ks;
        Key16 etk;
        std::memcpy(etk.data(), enc, 16);
        lockpick.title_keys[keys::hexOf(rights, 16)] = etk;
        std::string log;
        auto extractLog = [&](const KeySet& k, const nca::TicketLookup& t) {
            log.clear();
            return extract(nca, k, t, out, why, &log);
        };
        NCHECK(extractLog(lockpick, none) && out == main_bytes);
        NCHECK(log.find("title key from title.keys, titlekek_02") != std::string::npos);

        // A wrong title.keys entry (stale, or another format) doesn't hide a good ticket.
        KeySet stale = ks;
        Key16 bad;
        bad.fill(0x5A);
        stale.title_keys[keys::hexOf(rights, 16)] = bad;
        NCHECK(extractLog(stale, tik) && out == main_bytes);
        NCHECK(log.find("title key from the ticket") != std::string::npos);
        NCHECK(!extractLog(stale, none));
        NCHECK(log.find("no title key decrypts the ExeFS") != std::string::npos);
    }

    bktrTests(ks);
    compressedTests(ks);

    std::printf(g_fail ? "nca: %d FAILURE(S)\n" : "nca: all checks passed\n", g_fail);
    return g_fail;
}
