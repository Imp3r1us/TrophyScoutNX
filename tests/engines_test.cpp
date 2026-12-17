// RomFS reader, NCA RomFS section and the engine scanners, on synthetic files (DUMMY keys).
#include "analyzer.h"
#include "crypto.h"
#include "engines.h"
#include "gamefiles.h"
#include "keys.h"
#include "nca.h"

#include <algorithm>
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
#define ECHECK(c)                                                         \
    do {                                                                  \
        if (!(c)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);      \
            ++g_fail;                                                     \
        }                                                                 \
    } while (0)

void p32(std::vector<u8>& v, size_t at, u32 x) {
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<u8>(x >> (8 * i));
}
void p64(std::vector<u8>& v, size_t at, u64 x) {
    for (int i = 0; i < 8; ++i) v[at + i] = static_cast<u8>(x >> (8 * i));
}
void a32(std::vector<u8>& v, u32 x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<u8>(x >> (8 * i)));
}
void aBytes(std::vector<u8>& v, const std::string& s) { v.insert(v.end(), s.begin(), s.end()); }

// il2cpp metadata with literals, an identifier table, and three types: the enum Game.Trophies.TrophyId
// {None, FirstStep, BOSS_DOWN = 2, Secret = -1}, the enum Color {Red, Blue}, and a class Player {x, y}.
// v27: raw int32 values, v29: compressed ones.
// v24 comes as 24.0 (sub = 0: 104-byte types, 16-byte fields) or 24.2+ (sub = 2: 92 / 12).
std::vector<u8> makeMetadata(u32 version = 27, int sub = 2) {
    std::string idents;
    std::vector<u32> at;
    for (const char* n : {"AchievementManager", "ACH_FIRST_BLOOD", "PlayerController", "value__", "TrophyId",
                          "Game.Trophies", "None", "FirstStep", "BOSS_DOWN", "Secret", "Color", "Red", "Blue",
                          "Player", "x", "y", ""}) {
        at.push_back(static_cast<u32>(idents.size()));
        idents += n;
        idents.push_back('\0');
    }
    enum { kValue = 3, kTrophyId, kNs, kNone, kFirst, kBoss, kSecret, kColor, kRed, kBlue, kPlayer, kX, kY, kEmpty };
    const std::string lit1 = "NEW_ACHIEVEMENT_2_3";
    const std::string lit2 = "savegame.sav";
    const std::string litdata = lit1 + lit2;

    const bool v27 = version >= 27;
    const bool v240 = version == 24 && sub == 0;
    const u32 fld_rec = v240 ? 16 : 12, td_rec = v27 ? 88 : v240 ? 104 : 92;
    const u32 fs_at = v27 ? 32 : v240 ? 48 : 36, fc_at = v27 ? 68 : v240 ? 84 : 72;
    // fields: 0 value__ 1 None 2 FirstStep 3 BOSS_DOWN 4 Secret | 5 value__ 6 Red 7 Blue | 8 x 9 y
    const u32 field_names[] = {kValue, kNone, kFirst, kBoss, kSecret, kValue, kRed, kBlue, kX, kY};
    std::vector<u8> fields;
    for (u32 n : field_names) {
        std::vector<u8> r(fld_rec, 0);
        p32(r, 0, at[n]);
        fields.insert(fields.end(), r.begin(), r.end());
    }
    // default values: field -> data
    std::vector<u8> blob, defaults;
    auto addDefault = [&](u32 field, s32 v) {
        a32(defaults, field);
        a32(defaults, 0);
        a32(defaults, static_cast<u32>(blob.size()));
        if (version >= 29) {   // compressed signed int
            const u32 u = v < 0 ? (static_cast<u32>(-(v + 1)) << 1) | 1 : static_cast<u32>(v) << 1;
            if (u < 0x80) blob.push_back(static_cast<u8>(u));
            else { blob.push_back(static_cast<u8>(0x80 | (u >> 8))); blob.push_back(static_cast<u8>(u)); }
        } else {
            a32(blob, static_cast<u32>(v));
        }
    };
    addDefault(1, 0);
    addDefault(2, 1);
    addDefault(3, 2);
    addDefault(4, -1);
    addDefault(6, 0);
    addDefault(7, 1);
    // type definitions
    std::vector<u8> types;
    auto addType = [&](u32 name, u32 ns, u32 field_start, u16 count) {
        std::vector<u8> r(td_rec, 0);
        p32(r, 0, at[name]);
        p32(r, 4, at[ns]);
        p32(r, fs_at, field_start);
        const u32 c = fc_at;
        r[c] = static_cast<u8>(count);
        r[c + 1] = static_cast<u8>(count >> 8);
        types.insert(types.end(), r.begin(), r.end());
    };
    addType(kTrophyId, kNs, 0, 5);
    addType(kColor, kEmpty, 5, 3);
    addType(kPlayer, kEmpty, 8, 2);

    std::vector<u8> m(0x100, 0);
    p32(m, 0, 0xFAB11BAF);
    p32(m, 4, version);
    auto place = [&](u32 hdr, const std::vector<u8>& d) {
        p32(m, hdr, static_cast<u32>(m.size()));
        p32(m, hdr + 4, static_cast<u32>(d.size()));
        m.insert(m.end(), d.begin(), d.end());
    };
    std::vector<u8> lits;
    a32(lits, static_cast<u32>(lit1.size()));
    a32(lits, 0);
    a32(lits, static_cast<u32>(lit2.size()));
    a32(lits, static_cast<u32>(lit1.size()));
    place(8, lits);
    place(16, std::vector<u8>(litdata.begin(), litdata.end()));
    place(24, std::vector<u8>(idents.begin(), idents.end()));
    place(64, defaults);
    place(72, blob);
    place(96, fields);
    place(160, types);
    return m;
}

void checkEnums(u32 version, int sub = 2) {
    std::string why;
    const auto enums = engines::il2cppEnums(makeMetadata(version, sub), why);
    if (!why.empty()) std::printf("  il2cppEnums v%u: %s\n", version, why.c_str());
    ECHECK(enums.size() == 2);
    if (enums.size() != 2) return;
    ECHECK(enums[0].name == "TrophyId" && enums[0].ns == "Game.Trophies");
    ECHECK(enums[0].members.size() == 4);
    if (enums[0].members.size() == 4) {
        ECHECK(enums[0].members[1].name == "FirstStep" && enums[0].members[1].value == 1);
        ECHECK(enums[0].members[2].name == "BOSS_DOWN" && enums[0].members[2].value == 2);
        ECHECK(enums[0].members[3].name == "Secret" && enums[0].members[3].value == -1);
    }
    ECHECK(enums[1].name == "Color" && enums[1].members.size() == 2);
}

std::vector<u8> makeDataWin() {
    // FORM { GEN8 (4 bytes), STRG { count, offsets, {len, chars, NUL}... } }
    const std::vector<std::string> strs = {"trophy_all_endings", "config.ini", "hello"};
    std::vector<u8> strg;
    a32(strg, static_cast<u32>(strs.size()));
    const size_t table = strg.size();
    for (size_t i = 0; i < strs.size(); ++i) a32(strg, 0);
    const u64 strg_data_abs = 8 + 12 + 8;   // FORM hdr + GEN8 chunk + STRG hdr
    for (size_t i = 0; i < strs.size(); ++i) {
        p32(strg, table + i * 4, static_cast<u32>(strg_data_abs + strg.size()));
        a32(strg, static_cast<u32>(strs[i].size()));
        aBytes(strg, strs[i]);
        strg.push_back(0);
    }
    std::vector<u8> w;
    aBytes(w, "FORM");
    a32(w, 0);
    aBytes(w, "GEN8");
    a32(w, 4);
    a32(w, 0x12345678);
    aBytes(w, "STRG");
    a32(w, static_cast<u32>(strg.size()));
    w.insert(w.end(), strg.begin(), strg.end());
    p32(w, 4, static_cast<u32>(w.size() - 8));
    return w;
}

struct RFile {
    std::string name;
    std::vector<u8> data;
};

// Root: achievements.json, data.win; /Data: global-metadata.dat
std::vector<u8> makeRomfs(const std::vector<RFile>& root_files, const std::vector<RFile>& data_files) {
    constexpr u32 E = 0xFFFFFFFF;
    std::vector<u8> dirs, files, data;
    auto pad4 = [](std::vector<u8>& v) {
        while (v.size() % 4) v.push_back(0);
    };
    // dir entries: root at 0, "Data" at 0x18
    std::vector<u8> root(0x18, 0), dd(0x18 + 4, 0);
    const u32 data_dir_off = 0x18;
    std::vector<std::pair<size_t, const RFile*>> entries;   // file meta offsets

    auto addFiles = [&](const std::vector<RFile>& list, u32 parent) -> u32 {
        u32 first = E;
        size_t prev = static_cast<size_t>(-1);
        for (const auto& f : list) {
            const size_t off = files.size();
            std::vector<u8> e(0x20, 0);
            p32(e, 0, parent);
            p32(e, 4, E);
            p64(e, 8, data.size());
            p64(e, 0x10, f.data.size());
            p32(e, 0x18, E);
            p32(e, 0x1C, static_cast<u32>(f.name.size()));
            aBytes(e, f.name);
            pad4(e);
            files.insert(files.end(), e.begin(), e.end());
            data.insert(data.end(), f.data.begin(), f.data.end());
            while (data.size() % 16) data.push_back(0);
            if (prev != static_cast<size_t>(-1)) p32(files, prev + 4, static_cast<u32>(off));
            else first = static_cast<u32>(off);
            prev = off;
        }
        return first;
    };
    const u32 root_first = addFiles(root_files, 0);
    const u32 data_first = addFiles(data_files, data_dir_off);

    p32(root, 0, 0);
    p32(root, 4, E);
    p32(root, 8, data_dir_off);
    p32(root, 0xC, root_first);
    p32(root, 0x10, E);
    p32(root, 0x14, 0);
    p32(dd, 0, 0);
    p32(dd, 4, E);
    p32(dd, 8, E);
    p32(dd, 0xC, data_first);
    p32(dd, 0x10, E);
    p32(dd, 0x14, 4);
    std::memcpy(&dd[0x18], "Data", 4);
    dirs.insert(dirs.end(), root.begin(), root.end());
    dirs.insert(dirs.end(), dd.begin(), dd.end());

    std::vector<u8> img(0x50, 0);
    const u64 dir_hash = 0x50, dir_meta = dir_hash + 4, file_hash = dir_meta + dirs.size();
    const u64 file_meta = file_hash + 4, data_off = (file_meta + files.size() + 15) & ~15ull;
    p64(img, 0, 0x50);
    p64(img, 8, dir_hash);
    p64(img, 0x10, 4);
    p64(img, 0x18, dir_meta);
    p64(img, 0x20, dirs.size());
    p64(img, 0x28, file_hash);
    p64(img, 0x30, 4);
    p64(img, 0x38, file_meta);
    p64(img, 0x40, files.size());
    p64(img, 0x48, data_off);
    a32(img, E);
    img.insert(img.end(), dirs.begin(), dirs.end());
    a32(img, E);
    img.insert(img.end(), files.begin(), files.end());
    img.resize(data_off, 0);
    img.insert(img.end(), data.begin(), data.end());
    return img;
}

bool hasId(const Analysis& a, const char* t) {
    return std::any_of(a.achievement_ids.begin(), a.achievement_ids.end(), [&](const FoundString& f) { return f.text == t; });
}
bool hasSave(const Analysis& a, const char* t) {
    return std::any_of(a.save_hints.begin(), a.save_hints.end(), [&](const FoundString& f) { return f.text == t; });
}

void checkScan(const GameFiles& gf) {
    ECHECK(gf.files.size() == 3);
    ECHECK(gf.find("/data/GLOBAL-METADATA.DAT") != nullptr);
    Analysis a;
    engines::scanGameFiles(gf, a);
    analyzer::guessReader(a);
    ECHECK(std::find(a.engines.begin(), a.engines.end(), "Unity (il2cpp)") != a.engines.end());
    ECHECK(std::find(a.engines.begin(), a.engines.end(), "GameMaker") != a.engines.end());
    ECHECK(hasId(a, "ACH_FIRST_BLOOD"));       // il2cpp identifier
    ECHECK(hasId(a, "NEW_ACHIEVEMENT_2_3"));   // il2cpp literal
    ECHECK(hasSave(a, "savegame.sav"));
    ECHECK(hasId(a, "trophy_all_endings"));    // GameMaker STRG
    ECHECK(hasSave(a, "config.ini"));
    ECHECK(hasId(a, "BEAT_CHAPTER_1"));        // achievements.json tokens
    ECHECK(hasId(a, "collect_all_7"));
    ECHECK(!hasId(a, "name"));
    ECHECK(!a.game_files.empty());
    ECHECK(!hasId(a, "AchievementManager"));
    // TrophyId found as an achievement enum (None dropped), Color not
    ECHECK(a.achievement_enums.size() == 1);
    if (!a.achievement_enums.empty()) {
        ECHECK(a.achievement_enums[0].name == "Game.Trophies.TrophyId");
        ECHECK(a.achievement_enums[0].members.size() == 3);
    }
    ECHECK(std::any_of(a.achievement_strings.begin(), a.achievement_strings.end(),
                       [](const FoundString& f) { return f.text == "Chapter 1"; }));   // name from the json
    for (const auto& n : a.game_files_notes) std::printf("  note: %s\n", n.c_str());
}

} // namespace

int runEngineTests() {
    {
        const auto s1 = engines::numberedSeries({"AC03", "AC01", "AC02", "AC10", "AC11", "AC44x", "TR1", "Hello"});
        ECHECK(s1.size() == 5 && s1.front() == "AC01" && s1.back() == "AC11");
        ECHECK(engines::numberedSeries({"AC01", "AC02", "AC03"}).empty());     // too few
        ECHECK(engines::numberedSeries({"MP01", "MP02", "MP03", "MP04", "MP05"}).empty());   // not an id prefix
    }
    checkEnums(24, 0);
    checkEnums(24, 2);
    checkEnums(27);
    checkEnums(29);
    const std::string json = R"({"achievements":[{"id":"BEAT_CHAPTER_1","name":"Chapter 1"},{"id":"collect_all_7","name":"All"}]})";
    const std::vector<u8> img = makeRomfs({{"achievements.json", std::vector<u8>(json.begin(), json.end())},
                                           {"data.win", makeDataWin()}},
                                          {{"global-metadata.dat", makeMetadata()}});

    // 1. Plain RomFS image
    {
        GameFiles gf;
        std::string why;
        ECHECK(romfs::open(img.size(), [&](u64 off, void* b, size_t n) {
            if (off + n > img.size()) return false;
            std::memcpy(b, img.data() + off, n);
            return true;
        }, gf, why));
        checkScan(gf);
    }

    // 2. The same RomFS inside an encrypted NCA section (IVFC, CTR), key area path.
    {
        KeySet ks;
        for (int i = 0; i < 32; ++i) ks.header_key[i] = static_cast<u8>(0x10 + i * 7);
        ks.has_header_key = true;
        for (int i = 0; i < 16; ++i) ks.key_area_key_application[0][i] = static_cast<u8>(0x40 + i);
        ks.has_key_area_key_application[0] = true;
        u8 ctr_key[16];
        for (int i = 0; i < 16; ++i) ctr_key[i] = static_cast<u8>(0xC0 + i);

        const u64 sec_start = 0xC00, level_off = 0x400;   // fake hash levels first
        std::vector<u8> section(level_off, 0x33);
        section.insert(section.end(), img.begin(), img.end());
        section.resize((section.size() + 0x1FF) & ~static_cast<size_t>(0x1FF), 0);
        std::vector<u8> nca(sec_start + section.size(), 0);
        u8* h = nca.data();
        std::memcpy(h + 0x200, "NCA3", 4);
        h[0x220] = 1;   // key generation 1 -> _00
        p32(nca, 0x240, static_cast<u32>(sec_start / 0x200));
        p32(nca, 0x244, static_cast<u32>(nca.size() / 0x200));
        crypto::aesEcbEncryptBlock(ks.key_area_key_application[0].data(), ctr_key, h + 0x320);
        u8* fsh = h + 0x400;
        fsh[2] = 0;   // RomFS
        fsh[3] = 3;   // IVFC
        fsh[4] = 3;   // CTR
        std::memcpy(fsh + 0x8, "IVFC", 4);
        p64(nca, 0x400 + 0x90, level_off);
        p64(nca, 0x400 + 0x98, img.size());
        const u8 sctr[8] = {9, 0, 0, 0, 1, 2, 3, 4};
        std::memcpy(fsh + 0x140, sctr, 8);
        u8 iv[16];
        for (int j = 0; j < 8; ++j) iv[j] = sctr[7 - j];
        u64 c = sec_start >> 4;
        for (int i = 15; i >= 8; --i) {
            iv[i] = static_cast<u8>(c & 0xFF);
            c >>= 8;
        }
        crypto::aesCtrCrypt(ctr_key, iv, section.data(), section.size());
        std::memcpy(nca.data() + sec_start, section.data(), section.size());
        crypto::aesXtsEncrypt(ks.header_key, nca.data(), 0xC00, 0, 0x200);

        nca::Source src;
        src.size = nca.size();
        src.read = [&](u64 off, void* b, size_t n) {
            if (off + n > nca.size()) return false;
            std::memcpy(b, nca.data() + off, n);
            return true;
        };
        nca::Source view;
        std::string why;
        ECHECK(nca::openRomfs(src, ks, nullptr, view, why));
        if (!why.empty()) std::printf("  openRomfs: %s\n", why.c_str());
        GameFiles gf;
        ECHECK(romfs::open(view.size, view.read, gf, why));
        checkScan(gf);
    }

    std::printf(g_fail ? "engines: %d FAILURE(S)\n" : "engines: all checks passed\n", g_fail);
    return g_fail;
}
