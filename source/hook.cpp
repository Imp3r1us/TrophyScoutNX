#include "hook.h"

#include "analyzer.h"
#include "json.h"
#include "level5.h"
#include "nso.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <unordered_set>
#include <unordered_map>
#include <cstdint>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace hook {

namespace {

bool g_direct_report = false;   // setDirectReport: the direct report is off by default

constexpr u32 kCaveInstructions = 17;
constexpr u64 kCaveStride = 80;          // up to 19 instructions, 16-aligned
constexpr size_t kMaxHooks = 4;
// Unity: the game's own layer and the console's can both be candidates (SUPERHOT: Achievement.Report reaches
// SystemAchievement.Report only when the console's table has the id), so a few more hooks; they drop again when
// the names don't fit after .text.
constexpr size_t kMaxIl2cppHooks = 6;
constexpr u32 kMaxValue = 4094;          // the range check is a 12-bit compare

struct Image {
    std::vector<u8> mem;
    u64 text_off = 0, text_size = 0, ro_off = 0, ro_size = 0, data_off = 0, data_size = 0, end = 0, mapped = 0;
    u64 dynsym = 0, dynsym_size = 0, dynstr = 0, dynstr_size = 0;   // in main (exported symbols, when kept)
    u8 build_id[32] = {};
    std::vector<std::pair<u64, u64>> relative;   // slot -> target (R_AARCH64_RELATIVE)
    bool aarch32 = false;                        // a 32-bit main (loadImage with allow32): no relocations applied

    u32 rd32(u64 at) const {
        if (at + 4 > mem.size()) return 0;
        u32 v;
        std::memcpy(&v, &mem[at], 4);
        return v;
    }
    u64 rd64(u64 at) const {
        if (at + 8 > mem.size()) return 0;
        u64 v;
        std::memcpy(&v, &mem[at], 8);
        return v;
    }
};

std::string hexOf(u64 v) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

bool loadImage(const std::string& path, Image& img, std::string& why, bool allow32 = false) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        why = "can't open " + path;
        return false;
    }
    // Header, then one segment at a time: the whole compressed file never sits next to the image (an applet has
    // little memory, and a failed allocation aborts).
    NsoHeader h;
    if (std::fread(&h, sizeof(h), 1, fp) != 1) {
        std::fclose(fp);
        why = "main is too small";
        return false;
    }
    if (std::memcmp(h.magic, "NSO0", 4) != 0) {
        std::fclose(fp);
        why = "main is not an NSO";
        return false;
    }
    std::fseek(fp, 0, SEEK_END);
    const u64 file_size = static_cast<u64>(std::ftell(fp));
    std::memcpy(img.build_id, h.module_id, 32);
    const NsoSegmentHeader* segs[3] = {&h.text, &h.rodata, &h.data};
    const u32 file_sizes[3] = {h.text_file_size, h.rodata_file_size, h.data_file_size};
    img.end = static_cast<u64>(h.data.memory_offset) + h.data.decompressed_size + h.bss_size;
    img.mapped = (img.end + 0xFFF) & ~0xFFFull;
    // Up to the end of .data only: .bss is zeros (rd32 / rd64 read 0 past the end) and can be hundreds of MB.
    img.mem.assign(static_cast<size_t>(static_cast<u64>(h.data.memory_offset) + h.data.decompressed_size), 0);
    for (int i = 0; i < 3; ++i) {
        const NsoSegmentHeader& s = *segs[i];
        const bool lz4 = (h.flags & (1u << i)) != 0;
        if (static_cast<u64>(s.file_offset) + file_sizes[i] > file_size ||
            static_cast<u64>(s.memory_offset) + s.decompressed_size > img.mem.size() ||
            (!lz4 && file_sizes[i] < s.decompressed_size)) {
            std::fclose(fp);
            why = "NSO segment out of range";
            return false;
        }
        u8* dst = &img.mem[s.memory_offset];
        if (std::fseek(fp, static_cast<long>(s.file_offset), SEEK_SET) != 0) {
            std::fclose(fp);
            why = "can't read main";
            return false;
        }
        if (!lz4) {
            if (std::fread(dst, 1, s.decompressed_size, fp) != s.decompressed_size) {
                std::fclose(fp);
                why = "can't read main";
                return false;
            }
            continue;
        }
        std::unique_ptr<u8[]> packed(new (std::nothrow) u8[file_sizes[i] ? file_sizes[i] : 1]);
        if (!packed) {
            std::fclose(fp);
            why = "out of memory";
            return false;
        }
        if (std::fread(packed.get(), 1, file_sizes[i], fp) != file_sizes[i] ||
            !nso::decompressLz4Block(packed.get(), file_sizes[i], dst, s.decompressed_size, why)) {
            std::fclose(fp);
            if (why.empty()) why = "can't read main";
            return false;
        }
    }
    std::fclose(fp);
    img.text_off = h.text.memory_offset;
    img.text_size = h.text.decompressed_size;
    img.ro_off = h.rodata.memory_offset;
    img.ro_size = h.rodata.decompressed_size;
    img.data_off = h.data.memory_offset;
    img.data_size = h.data.decompressed_size;
    img.dynsym = img.ro_off + h.dynsym.offset;
    img.dynsym_size = h.dynsym.size;
    img.dynstr = img.ro_off + h.dynstr.offset;
    img.dynstr_size = h.dynstr.size;

    // MOD0 -> dynamic -> RELA: apply R_AARCH64_RELATIVE so pointers in .data can be followed.
    const u64 mod0 = img.rd32(4);
    if (mod0 + 16 > img.mem.size() || std::memcmp(&img.mem[mod0], "MOD0", 4) != 0) {
        why = "no MOD0 header in main";
        return false;
    }
    const u64 dyn = mod0 + static_cast<s32>(img.rd32(mod0 + 4));
    // The linker's end of .bss: the NSO header rounds bss up to the page, the rest of that page is free.
    const u64 bss_end = mod0 + static_cast<s32>(img.rd32(mod0 + 12));
    if (bss_end > img.data_off && bss_end <= img.mapped) img.end = bss_end;
    // A 32-bit (AArch32) main: its dynamic section holds 8-byte entries (tag, value), so read as 16-byte ones the first
    // tag is DT_NEEDED (1) with the value in its high half (Ni no Kuni: Wrath of the White Witch). The hooks are 64-bit
    // code: say so rather than "no relocations".
    if (dyn + 16 <= img.mem.size() && img.rd32(static_cast<u64>(dyn)) != 0 && img.rd32(static_cast<u64>(dyn)) < 0x40 &&
        img.rd32(static_cast<u64>(dyn) + 4) != 0 && img.rd32(static_cast<u64>(dyn) + 4) < 0x1000000) {
        bool aarch32 = true;
        for (u64 o = dyn; o + 8 <= img.mem.size() && o < dyn + 8 * 64; o += 8) {
            const u32 tag = img.rd32(o);
            if (tag == 0) break;
            if (tag > 0x40 && (tag < 0x60000000u || tag > 0x6fffffffu)) aarch32 = false;
        }
        if (aarch32 && allow32) {   // R_ARM_RELATIVE is REL: the pointers in .data already hold their main offsets
            img.aarch32 = true;
            return true;
        }
        if (aarch32) {
            why = "main is 32-bit ARM code (AArch32): TrophyScout's hooks are 64-bit code, 32-bit games aren't supported yet";
            return false;
        }
    }
    u64 rela = 0, relasz = 0, relaent = 24, relr = 0, relrsz = 0, symtab = 0, strtab = 0, strsz = 0, jmprel = 0, pltrelsz = 0;
    for (u64 o = dyn; o + 16 <= img.mem.size(); o += 16) {
        const u64 tag = img.rd64(o), val = img.rd64(o + 8);
        if (tag == 0) break;
        if (tag == 7) rela = val;
        else if (tag == 8) relasz = val;
        else if (tag == 9) relaent = val;
        else if (tag == 0x24) relr = val;      // DT_RELR (newer SDKs): relative relocations, addend in place
        else if (tag == 0x23) relrsz = val;
        else if (tag == 6) symtab = val;       // DT_SYMTAB / DT_STRTAB / DT_STRSZ: when the NSO header has no extents
        else if (tag == 5) strtab = val;
        else if (tag == 10) strsz = val;
        else if (tag == 0x17) jmprel = val;    // DT_JMPREL / DT_PLTRELSZ: the PLT's GOT slots
        else if (tag == 2) pltrelsz = val;
    }
    if ((img.dynsym_size == 0 || img.dynstr_size == 0) && symtab && strtab > symtab && strtab + strsz <= img.mem.size()) {
        img.dynsym = symtab;
        img.dynsym_size = strtab - symtab;
        img.dynstr = strtab;
        img.dynstr_size = strsz;
    }
    if (relr && relrsz && relr + relrsz <= img.mem.size()) {
        u64 where = 0;
        for (u64 o = relr; o < relr + relrsz; o += 8) {
            const u64 e = img.rd64(o);
            if ((e & 1) == 0) {
                where = e;
                img.relative.emplace_back(where, img.rd64(where));
                where += 8;
            } else {
                for (int i = 0; i < 63; ++i) {
                    if ((e >> (i + 1)) & 1) img.relative.emplace_back(where + i * 8ull, img.rd64(where + i * 8ull));
                }
                where += 63 * 8;
            }
        }
    }
    if ((rela == 0 || relaent != 24 || rela + relasz > img.mem.size()) && img.relative.empty()) {
        why = "no relocations in main";
        return false;
    }
    // Symbol relocations to main's own functions (ABS64, GLOB_DAT, JUMP_SLOT): exported functions are called
    // through the PLT and the GOT even from main itself, so they count as pointers to them.
    auto symbolValue = [&](u64 index) -> u64 {
        const u64 at = img.dynsym + index * 24;
        if (img.dynsym_size == 0 || index * 24 + 24 > img.dynsym_size || at + 24 > img.mem.size()) return 0;
        if (img.rd32(at + 4) >> 16 == 0) return 0;   // st_shndx 0: undefined (another module's)
        return img.rd64(at + 8);
    };
    auto apply = [&](u64 table, u64 size) {
        for (u64 o = table; table && o + 24 <= table + size && o + 24 <= img.mem.size(); o += 24) {
            const u64 slot = img.rd64(o), info = img.rd64(o + 8), addend = img.rd64(o + 16);
            const u32 type = static_cast<u32>(info & 0xFFFFFFFFu);
            if (slot + 8 > img.mem.size()) continue;
            u64 value;
            if (type == 0x403) {
                value = addend;   // RELATIVE
            } else if (type == 0x101 || type == 0x401 || type == 0x402) {
                const u64 sym = symbolValue(info >> 32);
                if (!sym) continue;
                value = sym + (type == 0x101 ? addend : 0);
            } else {
                continue;
            }
            std::memcpy(&img.mem[slot], &value, 8);
            img.relative.emplace_back(slot, value);
        }
    };
    apply(rela, relasz);
    if (jmprel && pltrelsz && jmprel + pltrelsz <= img.mem.size()) apply(jmprel, pltrelsz);
    return true;
}

// Il2CppCodeGenModule of an image: {const char* moduleName; u32 methodPointerCount; Il2CppMethodPointer* methodPointers}.
struct Module {
    u64 pointers = 0;
    u32 count = 0;
};

bool findModule(const Image& img, const std::string& image_name, Module& out) {
    const std::string key = image_name + std::string(1, '\0');
    const u8* begin = img.mem.data() + img.ro_off;
    const u8* end = begin + img.ro_size;
    for (const u8* p = begin; (p = std::search(p, end, key.begin(), key.end())) != end; ++p) {
        if (p == begin || p[-1] != 0) continue;
        const u64 addr = static_cast<u64>(p - img.mem.data());
        for (const auto& r : img.relative) {
            if (r.second != addr || (r.first & 7) != 0) continue;
            const u32 count = img.rd32(r.first + 8);
            const u64 ptrs = img.rd64(r.first + 16);
            if (count == 0 || count > 2000000 || ptrs < img.data_off || ptrs + count * 8ull > img.mem.size()) continue;
            out.pointers = ptrs;
            out.count = count;
            return true;
        }
    }
    return false;
}

// v23 - v24.1: Il2CppCodeRegistration {u32 methodPointersCount; Il2CppMethodPointer* methodPointers; ...}, found by
// its count (at least one more than the largest methodIndex: generic methods come after) followed by a pointer
// to that many code pointers. The smallest such table wins.
bool findGlobalTable(const Image& img, u32 needed, Module& out) {
    if (needed == 0) return false;
    out.count = 0;
    for (const auto& rel : img.relative) {
        const u64 slot = rel.first, ptrs = rel.second;
        if (slot < 8) continue;
        const u64 count = img.rd64(slot - 8);
        if (count < needed || count > needed * 2ull || (out.count && count >= out.count) || ptrs < img.ro_off ||
            ptrs + count * 8 > img.mem.size()) {
            continue;
        }
        size_t code = 0, zero = 0;
        const u32 probe = static_cast<u32>(std::min<u64>(count, 64));
        for (u32 k = 0; k < probe; ++k) {
            const u64 p = img.rd64(ptrs + k * 8ull);
            if (p == 0) ++zero;
            else if (p >= img.text_off && p < img.text_off + img.text_size) ++code;
        }
        if (code + zero == probe && code > probe / 2) {
            out.pointers = ptrs;
            out.count = static_cast<u32>(count);
        }
    }
    return out.count != 0;
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

bool contains(const std::string& s, const char* n) { return s.find(n) != std::string::npos; }
bool endsWith(const std::string& s, const char* n) {
    const size_t k = std::strlen(n);
    return s.size() >= k && s.compare(s.size() - k, k, n) == 0;
}

// A method that unlocks: Unlock / Award / Trigger / Grant... and not a getter, setter or UI.
// A parameter that holds an achievement's number: trophyId, achievementID, id, index, achievement.
bool idLikeParam(const std::string& name) {
    const std::string l = lower(name);
    return l == "id" || l == "index" || l == "idx" || l == "num" || endsWith(l, "id") || endsWith(l, "index") ||
           endsWith(l, "idx") || analyzer::achievementWord(l);
}

// A class of another platform's backend (SteamAchievements, PS4TrophyManager, XboxLiveAchievements...): usually dead
// code on Switch, but some ports run it with a Switch stub underneath (see `make`).
bool otherPlatform(const std::string& type) {
    const std::string t = lower(type);
    static const char* const kOther[] = {"steam", "xbox", "gdk", "ps3", "ps4", "ps5", "vita", "playstation", "psn", "gog",
                                         "galaxy", "epic", "eos", "origin", "stadia", "uwp", "winplatform", "windows",
                                         "orbis", "prospero", "sony", "scenp"};   // PS4 / PS5 SDK names (sceNpTrophy...)
    for (const char* p : kOther) {
        if (contains(t, p)) return true;
    }
    return false;
}

bool unlockingName(const std::string& method, const std::string& type, std::string& reason) {
    const std::string l = lower(method), t = lower(type);
    if (method.find('<') != std::string::npos) {
        reason = "compiler-generated";
        return false;
    }
    // SetAchievement("ACH_X") is how Steam-style ports unlock; other Set... methods are setters.
    const bool set_ach = l.rfind("setachiev", 0) == 0 || l.rfind("settroph", 0) == 0;
    const char* verbs[] = {"unlock", "award", "trigger", "grant", "give", "complete", "earn", "report", "push", "post",
                           "submit"};
    bool verb = set_ach;
    for (const char* v : verbs) verb |= contains(l, v);
    if (!verb) {
        reason = "name doesn't unlock";
        return false;
    }
    const char* not_prefix[] = {"get", "is", "has", "can", "show", "display", "load", "save", "try", "find", "was"};
    for (const char* p : not_prefix) {
        if (l.rfind(p, 0) == 0) {
            reason = std::string("starts with ") + p;
            return false;
        }
    }
    if (!set_ach && l.rfind("set", 0) == 0) {
        reason = "a setter";
        return false;
    }
    // queries, resets and progress, wherever the word is: AchievementWasAwarded, DebugResetAchievement...
    const char* not_words[] = {"reset", "clear", "debug", "exist", "was", "check", "remove", "revoke", "progress",
                               "query", "cheat", "test", "delete", "erase", "ifachiev"};
    for (const char* w : not_words) {
        if (contains(l, w)) {
            reason = std::string("not an unlock (") + w + ")";
            return false;
        }
    }
    for (size_t at = l.find("lock"); at != std::string::npos; at = l.find("lock", at + 1)) {
        if (at < 2 || l.compare(at - 2, 2, "un") != 0) {
            reason = "locks";
            return false;
        }
    }
    const char* ui[] = {"notification", "popup", "icon", "sprite", "ui.", "widget", "toast", "banner"};
    for (const char* u : ui) {
        if (contains(l, u) || contains(t, u)) {
            reason = "UI";
            return false;
        }
    }
    if (otherPlatform(t)) {
        reason = "other platform's code";
        return false;
    }
    return true;
}

void put32(std::vector<u8>& v, u32 x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<u8>(x >> (8 * i)));
}

void ipsRecord(std::vector<u8>& ips, u64 addr, const std::vector<u8>& data) {
    const u64 off = addr + 0x100;   // IPS offsets for NSOs count the 0x100-byte header
    ips.push_back(static_cast<u8>(off >> 24));
    ips.push_back(static_cast<u8>(off >> 16));
    ips.push_back(static_cast<u8>(off >> 8));
    ips.push_back(static_cast<u8>(off));
    ips.push_back(static_cast<u8>(data.size() >> 8));
    ips.push_back(static_cast<u8>(data.size()));
    ips.insert(ips.end(), data.begin(), data.end());
}

bool mkdirs(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!cur.empty() && cur.back() != ':') {
                if (mkdir(cur.c_str(), 0777) != 0 && errno != EEXIST) return false;
            }
        }
        if (i < path.size()) cur.push_back(path[i]);
    }
    return true;
}

bool writeFile(const std::string& path, const void* data, size_t n) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const bool ok = std::fwrite(data, 1, n, fp) == n;
    return std::fclose(fp) == 0 && ok;
}

// ---- Unreal Engine: its reflection data, in main itself --------------------------------------------------------
// UHT writes, for every UENUM, an array of FEnumeratorParam {const char* NameUTF8 ("EAchievement::X"); int64 Value}
// and, for every class, FNameNativePtrPair {const char* NameUTF8; FNativeFuncPtr Pointer} mapping each UFUNCTION's
// name to its exec thunk (execFoo(UObject* Context, FFrame& Stack, void* Result)). The thunk reads the parameters
// from the script frame and calls the C++ function: for an enum parameter, a byte load into w1 (w0 when static)
// right before the call.

bool identChar(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }

// The NUL-terminated string at `at` if it's printable and shorter than `max`, else "".
std::string cstrAt(const Image& img, u64 at, size_t max) {
    std::string s;
    for (u64 o = at; o < img.mem.size() && s.size() < max; ++o) {
        const char c = static_cast<char>(img.mem[o]);
        if (c == 0) return s;
        if (c < 0x20 || c > 0x7E) return std::string();
        s += c;
    }
    return std::string();
}

// An exec thunk execFoo(UObject* Context, FFrame& Stack, void* Result) reads Stack (x1) at once; the
// Z_Construct_UFunction_Foo stubs that UHT's name tables also point to (and that a {name, pointer} scan can pair
// with the next name) never do.
bool readsX1(const Image& img, u64 code) {
    for (int k = 0; k < 24; ++k) {
        const u32 w = img.rd32(code + 4ull * k);
        if ((w & 0xFFFFFFE0u) == 0xAA0103E0u) return true;                                     // mov xD, x1
        if ((w & 0x3B000000u) == 0x39000000u && ((w >> 5) & 31) == 1) return true;            // ldr/str [x1, #]
        if ((w & 0x3B200C00u) == 0x38000000u && ((w >> 5) & 31) == 1) return true;            // ldur/stur [x1, #]
        if ((w & 0x7FC00000u) == 0x29400000u && ((w >> 5) & 31) == 1) return true;            // ldp [x1, #]
        if ((w & 0x7FC00000u) == 0x29400000u && ((w >> 5) & 31) == 1) return true;
        if ((w & 31) == 1 && ((w & 0x9F000000u) == 0x90000000u || (w & 0x7F800000u) == 0x52800000u ||
                              (w & 0xFF000000u) == 0x91000000u)) return false;                // x1 set first
        if (w == 0xD65F03C0u || (w & 0xFC000000u) == 0x94000000u) return false;              // ret / bl
    }
    return false;
}

struct UeEnum {
    std::string name;
    std::vector<il2cpp::EnumMember> members;
};

struct UeFunction {
    std::string name;
    u64 thunk = 0;
};

void unrealReflection(const Image& img, std::vector<UeEnum>& enums, std::vector<UeFunction>& functions) {
    std::vector<u64> slots;
    slots.reserve(img.relative.size());
    for (const auto& r : img.relative) slots.push_back(r.first);
    std::sort(slots.begin(), slots.end());
    auto relocated = [&](u64 at) { return std::binary_search(slots.begin(), slots.end(), at); };
    const u64 ro_end = img.ro_off + img.ro_size, text_end = img.text_off + img.text_size;
    for (const auto& r : img.relative) {
        if ((r.first & 7) || r.second < img.ro_off || r.second >= ro_end) continue;
        const std::string s = cstrAt(img, r.second, 160);
        if (s.size() < 3) continue;
        const size_t sep = s.find("::");
        bool ident = true;
        for (size_t i = 0; i < s.size() && ident; ++i) ident = identChar(s[i]) || (sep != std::string::npos && (i == sep || i == sep + 1));
        if (!ident) continue;
        if (sep != std::string::npos) {
            if (sep == 0 || sep + 2 >= s.size() || s.find("::", sep + 2) != std::string::npos || relocated(r.first + 8)) continue;
            const s64 v = static_cast<s64>(img.rd64(r.first + 8));
            if (v < -1 || v > (1 << 20)) continue;
            const std::string type = s.substr(0, sep), member = s.substr(sep + 2);
            auto it = std::find_if(enums.begin(), enums.end(), [&](const UeEnum& e) { return e.name == type; });
            if (it == enums.end()) {
                enums.push_back(UeEnum{type, {}});
                it = enums.end() - 1;
            }
            if (std::none_of(it->members.begin(), it->members.end(), [&](const il2cpp::EnumMember& m) { return m.name == member; })) {
                it->members.push_back(il2cpp::EnumMember{member, v});
            }
        } else if (relocated(r.first + 8)) {
            const u64 code = img.rd64(r.first + 8);
            if (code < img.text_off || code >= text_end) continue;
            const std::string l = lower(s);
            if (!analyzer::achievementWord(l) || !readsX1(img, code)) continue;
            if (std::none_of(functions.begin(), functions.end(), [&](const UeFunction& f) { return f.thunk == code; })) {
                functions.push_back(UeFunction{s, code});
            }
        }
    }
    // UENUMs of the plain C++ form (UEnum::ECppForm::Regular) name their members without "Type::" (GTA Trilogy's
    // Achievements: "FIRST_DAY_ON_THE_JOB", 91): they are read from UHT's FEnumParams {OuterFunc (code),
    // DisplayNameFunc (code or null), NameUTF8, CppTypeUTF8, EnumeratorParams, int32 NumEnumerators, ...}.
    std::vector<std::pair<u64, u64>> rel(img.relative.begin(), img.relative.end());
    std::sort(rel.begin(), rel.end());
    auto target = [&](u64 slot) -> u64 {
        auto it = std::lower_bound(rel.begin(), rel.end(), std::pair<u64, u64>(slot, 0));
        return it != rel.end() && it->first == slot ? it->second : 0;
    };
    auto plainIdent = [&](u64 at) {
        if (at < img.ro_off || at >= ro_end) return std::string();
        const std::string s = cstrAt(img, at, 160);
        if (s.empty() || (s[0] >= '0' && s[0] <= '9')) return std::string();
        for (char c : s) {
            if (!identChar(c)) return std::string();
        }
        return s;
    };
    for (const auto& r : rel) {
        if ((r.first & 7) || r.second < img.text_off || r.second >= text_end) continue;   // OuterFunc
        const u64 s = r.first;
        const u64 display = target(s + 8);
        if (display ? (display < img.text_off || display >= text_end) : img.rd64(s + 8) != 0) continue;
        const std::string name = plainIdent(target(s + 16));
        if (name.empty() || plainIdent(target(s + 24)).empty()) continue;
        const u64 arr = target(s + 32);
        const u32 n = img.rd32(s + 40);
        if (!arr || n < 2 || n > 4096 || relocated(s + 40)) continue;
        if (std::any_of(enums.begin(), enums.end(), [&](const UeEnum& e) { return e.name == name; })) continue;
        UeEnum e{name, {}};
        for (u32 i = 0; i < n; ++i) {
            const std::string member = plainIdent(target(arr + 16ull * i));
            const s64 v = static_cast<s64>(img.rd64(arr + 16ull * i + 8));
            if (member.empty() || relocated(arr + 16ull * i + 8) || v < -1 || v > (1 << 20)) {
                e.members.clear();
                break;
            }
            e.members.push_back(il2cpp::EnumMember{member, v});
        }
        if (e.members.size() == n) enums.push_back(e);
    }
}

// Sorted (slot, target) relocations, for lookups.
struct Relocs {
    std::vector<std::pair<u64, u64>> v;
    explicit Relocs(const Image& img) : v(img.relative) { std::sort(v.begin(), v.end()); }
    u64 at(u64 slot) const {   // 0 when not relocated
        auto it = std::lower_bound(v.begin(), v.end(), std::pair<u64, u64>(slot, 0));
        return it != v.end() && it->first == slot ? it->second : 0;
    }
};

// Addresses a function's first instructions build with adrp + add / ldr.
std::vector<u64> codeRefs(const Image& img, u64 f, int n) {
    std::vector<u64> out;
    for (int k = 0; k < n; ++k) {
        const u64 a = f + 4ull * k;
        const u32 w = img.rd32(a);
        if ((w & 0x9F000000u) != 0x90000000u) continue;
        s64 imm = static_cast<s64>((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3));
        if (imm & (1 << 20)) imm -= (1 << 21);
        const u64 page = (a & ~0xFFFull) + static_cast<u64>(imm << 12);
        const u32 rd = w & 31;
        for (int j = 1; j < 4; ++j) {
            const u32 x = img.rd32(a + 4ull * j);
            if ((x & 0xFFC00000u) == 0x91000000u && ((x >> 5) & 31) == rd) {
                out.push_back(page + ((x >> 10) & 0xFFF));
                break;
            }
            if ((x & 0xFFC00000u) == 0xF9400000u && ((x >> 5) & 31) == rd) {
                out.push_back(page + ((x >> 10) & 0xFFF) * 8);
                break;
            }
        }
    }
    return out;
}

// UHT's FFunctionParams for a UFUNCTION (found by its name string) has a
// PropertyArray of FPropertyParams {NameUTF8, ..., Z_Construct_UEnum_X for an enum}; that function builds the
// UEnum from FEnumParams, whose name is the enum's. Returns the parameter that has enum_name's type, or "".
std::string ueEnumParam(const Image& img, const Relocs& rel, const std::string& name, const std::string& enum_name) {
    const u64 text_end = img.text_off + img.text_size, ro_end = img.ro_off + img.ro_size;
    // Every copy of the name (the native pair and UHT's params may use different ones).
    std::vector<u64> copies;
    const std::string key = std::string(1, '\0') + name + std::string(1, '\0');
    const u8* begin = img.mem.data() + img.ro_off;
    const u8* end = begin + img.ro_size;
    for (const u8* p = begin; (p = std::search(p, end, key.begin(), key.end())) != end; ++p) {
        copies.push_back(static_cast<u64>(p - img.mem.data()) + 1);
    }
    for (const auto& r : rel.v) {
        if (std::find(copies.begin(), copies.end(), r.second) == copies.end()) continue;
        const u64 slot = r.first;
        const u64 next = rel.at(slot + 8);
        if (next && next >= img.text_off && next < text_end) continue;   // the native pair itself (.text starts at 0)
        for (int k = 1; k < 6; ++k) {
            const u64 arr = rel.at(slot + 8ull * k);   // UHT's tables live in .data.rel.ro (the end of .rodata)
            if (arr < img.ro_off || arr >= img.mapped || !rel.at(arr)) continue;
            for (int j = 0; j < 16; ++j) {
                const u64 prop = rel.at(arr + 8ull * j);
                if (!prop) break;
                const u64 pname = rel.at(prop);
                if (pname < img.ro_off || pname >= ro_end) break;
                for (int m = 1; m < 8; ++m) {
                    const u64 f = rel.at(prop + 8ull * m);
                    if (!f) continue;
                    if (f < img.text_off || f >= text_end) break;
                    for (u64 a : codeRefs(img, f, 48)) {
                        for (int e = 0; e < 12; ++e) {
                            const u64 str = rel.at(a + 8ull * e);
                            if (str >= img.ro_off && str < ro_end && cstrAt(img, str, 160) == enum_name) {
                                return cstrAt(img, pname, 160);
                            }
                        }
                    }
                    break;
                }
            }
            break;
        }
    }
    return std::string();
}

// The enums of achievement ids among Unreal's UENUMs: byte values, sentinels and markers dropped, condition
// kinds (most members named ..._COUNT) and states left out.
std::vector<UeEnum> ueAchievementEnums(const std::vector<UeEnum>& enums, std::vector<std::string>& log) {
    std::vector<UeEnum> out;
    for (const UeEnum& e : enums) {
        if (!analyzer::isAchievementEnumName(e.name)) continue;
        const std::string l = lower(e.name);
        std::vector<il2cpp::EnumMember> members;
        bool bytes = true;
        size_t counts = 0;
        s64 lo = INT64_MAX, hi = INT64_MIN;
        for (const auto& m : e.members) {
            lo = std::min(lo, m.value);
            hi = std::max(hi, m.value);
        }
        // A sentinel word alone (None, MAX) is a marker anywhere; as a prefix or suffix only at either end of the
        // values (NUM_ACHIEVEMENTS last), since achievements are named that way too (FIRST_DAY_ON_THE_JOB,
        // ALL_DRESSED_UP_FOR_SAN_FIERRO).
        auto marker = [&](const il2cpp::EnumMember& m) {
            if (!analyzer::isSentinelMember(m.name)) return false;
            const std::string ml = lower(m.name);
            const bool word = ml.find('_') == std::string::npos || ml.compare(0, 3, "max") == 0;
            return word || m.value == lo || m.value == hi;
        };
        for (const auto& m : e.members) {
            if (m.value > 255) bytes = false;
            const std::string ml = lower(m.name);
            if (contains(ml, "count") || contains(ml, "value") || contains(ml, "num")) ++counts;
            if (!marker(m) && !contains(ml, "_max") && m.value >= 0) members.push_back(m);
        }
        // Members after COUNT / MAX (VERIFY, REMOVE = 255) are markers, not achievements.
        s64 end = INT64_MAX;
        for (const auto& m : e.members) {
            const std::string ml = lower(m.name);
            auto ends = [&](const char* x) {
                const size_t n = std::strlen(x);
                return ml.size() >= n && ml.compare(ml.size() - n, n, x) == 0 && (ml.size() == n || ml[ml.size() - n - 1] == '_');
            };
            if (ends("count") || ends("max") || ends("num")) end = std::min(end, m.value);
        }
        members.erase(std::remove_if(members.begin(), members.end(), [&](const il2cpp::EnumMember& m) { return m.value >= end; }),
                      members.end());
        if (!bytes || members.size() < 2) continue;
        // Achievement ids, not the kinds of condition they track (OCTOPATH II: MAIN_STORY_CLEAR_COUNT...).
        if (counts * 4 > e.members.size()) {
            log.push_back("enum " + e.name + ": left out (" + std::to_string(counts) + " of " +
                            std::to_string(e.members.size()) + " members are counts: condition kinds, not achievements)");
            continue;
        }
        if (contains(l, "status") || contains(l, "state")) {
            log.push_back("enum " + e.name + ": left out (a state, not achievements)");
            continue;
        }
        out.push_back(UeEnum{e.name, members});
    }
    return out;
}

s64 branchOffset(u32 w) {
    s64 off = w & 0x3FFFFFF;
    if (off & 0x2000000) off -= 0x4000000;
    return off * 4;
}

// The C++ function an exec thunk calls with a byte (an enum) in w0 / w1: 0 when there's none.
u64 thunkTarget(const Image& img, u64 thunk, u32& reg) {
    int load_at = -100;
    u32 load_reg = 32;
    u64 found = 0;
    for (int k = 0; k < 128; ++k) {
        const u64 a = thunk + 4ull * k;
        const u32 w = img.rd32(a);
        if ((w & 0xFFE00C00u) == 0x38400000u || (w & 0xFFC00000u) == 0x39400000u) {   // ldurb / ldrb wN
            load_at = k;
            load_reg = w & 31;
        }
        const bool call = (w & 0xFC000000u) == 0x94000000u || (w & 0xFC000000u) == 0x14000000u;
        if (call && k - load_at <= 4 && load_reg <= 1) {
            const u64 t = a + branchOffset(w);
            if (t < thunk || t >= thunk + 512) {
                found = t;
                reg = load_reg;
            }
        }
        if (w == 0xD65F03C0u) break;   // ret
    }
    return found;
}

// Unreal 4.23+ / 5 names (FName = {u32 index, u32 number}) live in the name pool: entry = Blocks[index >> 16] +
// (index & 0xFFFF) * 2, a u16 header (bit 0 wide, length = header >> 6), then the characters. Every inlined
// lookup is `lsr xA, xI, #13; and xA, xA, #..fff8; add xT, xBase, xA; ldr xB, [xT, #K]` with xBase = adrp + add:
// &Blocks[0] = base + K. The address most of them agree on; 0 if they don't.
u64 ueNameBlocks(const Image& img, std::vector<std::string>& log) {
    std::map<u64, u32> votes;
    u64 val[32] = {};
    int at[32];
    for (int& x : at) x = -1000;
    const u64 text_end = img.text_off + img.text_size;
    int k = 0;
    for (u64 a = img.text_off; a + 4 <= text_end; a += 4, ++k) {
        const u32 w = img.rd32(a);
        if ((w & 0x9F000000u) == 0x90000000u) {   // adrp
            const s64 imm = static_cast<s64>((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3));
            val[w & 31] = (a & ~0xFFFull) + static_cast<u64>((imm & (1 << 20) ? imm - (1 << 21) : imm) << 12);
            at[w & 31] = k;
            continue;
        }
        if ((w & 0xFFC00000u) == 0x91000000u && k - at[(w >> 5) & 31] < 40) {   // add xD, xS, #imm
            const u32 src = (w >> 5) & 31, dst = w & 31;
            val[dst] = val[src] + ((w >> 10) & 0xFFF);
            at[dst] = at[src];
            continue;
        }
        if ((w & 0xFFFFFC00u) != 0xD34DFC00u) continue;   // lsr xA, xI, #13
        const u32 ra = w & 31;
        u32 step = 0;
        u32 rt = 32;
        u64 base_value = 0;
        for (int j = 1; j <= 8 && step < 3; ++j) {
            const u32 x = img.rd32(a + 4ull * j);
            if (step == 0 && (x & 0xFF800000u) == 0x92000000u && (x & 31) == ra && ((x >> 5) & 31) == ra) step = 1;
            else if (step == 1 && (x & 0xFFE0FC00u) == 0x8B000000u && ((x >> 16) & 31) == ra) {
                const u32 base = (x >> 5) & 31;
                if (k - at[base] > 40) break;
                rt = x & 31;
                base_value = val[base];
                step = 2;
            } else if (step == 2 && (x & 0xFFC00000u) == 0xF9400000u && ((x >> 5) & 31) == rt) {
                const u64 blocks = base_value + ((x >> 10) & 0xFFF) * 8;
                if (blocks >= img.ro_off + img.ro_size && blocks < img.end) ++votes[blocks];
                step = 3;
            }
        }
    }
    u64 best = 0;
    u32 n = 0, total = 0;
    for (const auto& v : votes) {
        total += v.second;
        if (v.second > n) {
            n = v.second;
            best = v.first;
        }
    }
    if (n < 3 || n * 2 < total) {
        log.push_back("names: the name pool wasn't found (" + std::to_string(n) + " of " + std::to_string(total) +
                      " lookups agree)");
        return 0;
    }
    log.push_back("names: the name pool's blocks at main+" + hexOf(best) + " (" + std::to_string(n) + " of " +
                  std::to_string(total) + " inlined lookups agree)");
    return best;
}

// The C++ function an exec thunk ends with: the last bl before its first ret, when x2 is loaded from the frame
// right before it (UAchievementWriteCallbackProxy::WriteAchievementProgress(ctx, pc, FName x2, float s0, int w3)).
u64 thunkFinalCall(const Image& img, u64 thunk) {
    u64 found = 0;
    int x2_at = -100;
    for (int k = 0; k < 400; ++k) {
        const u64 a = thunk + 4ull * k;
        const u32 w = img.rd32(a);
        if ((w & 0xFFC00000u) == 0xF9400000u && (w & 31) == 2) x2_at = k;                       // ldr x2, [..]
        if ((w & 0xFFC00000u) == 0xA9400000u && ((w & 31) == 2 || ((w >> 10) & 31) == 2)) x2_at = k;   // ldp
        if ((w & 0xFFE00C00u) == 0xF8400000u && (w & 31) == 2) x2_at = k;                       // ldur x2
        if ((w & 0xFC000000u) == 0x94000000u) {
            const u64 t = a + branchOffset(w);
            found = k - x2_at <= 8 ? t : 0;
        }
        if (w == 0xD65F03C0u) break;
    }
    return found;
}

} // namespace

std::vector<u32> reportCode(u64 at, const std::string& build_id_hex, u64 status) {
    std::vector<u32> c;
    if (build_id_hex.size() < 16) return c;
    u8 build[8];
    for (int i = 0; i < 8; ++i) build[i] = static_cast<u8>(std::stoul(build_id_hex.substr(static_cast<size_t>(i) * 2, 2), nullptr, 16));
    auto pc = [&] { return at + c.size() * 4; };
    auto str = [&](u32 rt, u32 off) { c.push_back(0xB9000000u | ((off / 4) << 10) | (10u << 5) | rt); };   // str wT, [x10, #off]
    auto mov = [&](u32 rd, u32 v) { c.push_back(0x52800000u | (v << 5) | rd); };                           // movz wD, #v
    std::vector<std::pair<size_t, u32>> lits;   // (instruction, data word index): ldr / adr to fix up
    // Horizon's kernel zeroes x8-x17 on the way back from every svc (Atmosphere's SvcHandler64): the mask (w13),
    // the offset, the session and the game's x8 (a method's indirect result address) live on the stack across them.
    // Frame: [sp] x0 x1, [sp+16] x8 x13 (mask), [sp+32] offset, [sp+40] session.
    c.push_back(0xA9BD07E0u);                                              // stp  x0, x1, [sp, #-48]!
    c.push_back(0xA90137E8u);                                              // stp  x8, x13, [sp, #16]
    // The status words (x11, recomputed after each svc): attempts, the connect's result, the send's result.
    auto statusPage = [&] {
        const s64 pg = static_cast<s64>((status & ~0xFFFull) - (pc() & ~0xFFFull)) / 4096;
        c.push_back(0x90000000u | ((static_cast<u32>(pg) & 3) << 29) | (((static_cast<u32>(pg) >> 2) & 0x7FFFF) << 5) | 11);
    };
    const u32 slo = static_cast<u32>(status & 0xFFF) / 4;
    auto statusStore = [&](u32 word) { c.push_back(0xB9000000u | ((slo + word) << 10) | (11u << 5) | 0); };   // str w0, [x11, #..]
    size_t latched = 0;   // cbnz w12, out: a run that already got LimitReached
    if (status) {
        statusPage();
        c.push_back(0xB9400000u | ((slo + 3) << 10) | (11u << 5) | 12);   // ldr  w12, [x11, #status + 12]: latched
        latched = c.size();
        c.push_back(0x3500000Cu);                                   // cbnz w12, out (no more connects this run)
        c.push_back(0xB9400000u | (slo << 10) | (11u << 5) | 12);   // ldr  w12, [x11, #status]
        c.push_back(0x1100058Cu);                                   // add  w12, w12, #1
        c.push_back(0xB9000000u | (slo << 10) | (11u << 5) | 12);   // str  w12, [x11, #status]
    }
    const s64 page = (0 - static_cast<s64>(pc() & ~0xFFFull)) / 4096;     // adrp x10, main (offset 0)
    c.push_back(0x90000000u | ((static_cast<u32>(page) & 3) << 29) | (((static_cast<u32>(page) >> 2) & 0x7FFFF) << 5) | 10);
    c.push_back(0xCB0A012Fu);                                              // sub  x15, x9, x10: the byte's main offset
    c.push_back(0xF90013EFu);                                              // str  x15, [sp, #32]
    lits.emplace_back(c.size(), 0);
    c.push_back(0x10000001u);                                              // adr  x1, "tnx:hook"
    c.push_back(0xD40003E1u);                                              // svc  0x1F ConnectToNamedPort
    if (status) {
        statusPage(), statusStore(1);                                      // its result
        // 0x10801 (LimitReached: the game has no session left): latched in the 4th word, so the rest of this run
        // sets its bits without a connect each (a resync's burst would otherwise try, and fail, once per bit).
        c.push_back(0x52810020u | 12);                                     // movz w12, #0x801
        c.push_back(0x72A0002Cu);                                          // movk w12, #1, lsl #16
        c.push_back(0x6B0C001Fu);                                          // cmp  w0, w12
        c.push_back(0x54000041u);                                          // b.ne +2
        statusStore(3);                                                    // str  w0, [x11, #status + 12]
    }
    const size_t cbnz = c.size();
    c.push_back(0x35000000u);                                              // cbnz w0, out (no port)
    c.push_back(0xF90017E1u);                                              // str  x1, [sp, #40]: the session
    c.push_back(0xD53BD06Au);                                              // mrs  x10, tpidrro_el0: the IPC buffer
    mov(11, 4); str(11, 0);                                                // type 4 (request)
    mov(11, 6); c.push_back(0x72B0000Bu); str(11, 4);                      // 6 data words, special header
    mov(11, 1); str(11, 8);                                                // send the process id
    str(31, 12); str(31, 16);                                              // (the kernel writes it)
    lits.emplace_back(c.size(), 3);
    c.push_back(0x1800000Bu); str(11, 20);                                 // ldr w11, 'TNXH'
    mov(11, 1); str(11, 24);                                               // version 1
    lits.emplace_back(c.size(), 4);
    c.push_back(0x1800000Bu); str(11, 28);                                 // build id 0-3
    lits.emplace_back(c.size(), 5);
    c.push_back(0x1800000Bu); str(11, 32);                                 // build id 4-7
    c.push_back(0xB94023EBu); str(11, 36);                                 // ldr w11, [sp, #32]: offset
    c.push_back(0xB9401BEBu); str(11, 40);                                 // ldr w11, [sp, #24]: mask
    c.push_back(0xF94017E0u);                                              // ldr  x0, [sp, #40]
    c.push_back(0xD4000421u);                                              // svc  0x21 SendSyncRequest
    if (status) statusPage(), statusStore(2);                              // its result
    c.push_back(0xF94017E0u);                                              // ldr  x0, [sp, #40]
    c.push_back(0xD40002C1u);                                              // svc  0x16 CloseHandle
    c[cbnz] |= (static_cast<u32>(c.size() - cbnz) & 0x7FFFF) << 5;
    if (latched) c[latched] |= (static_cast<u32>(c.size() - latched) & 0x7FFFF) << 5;
    c.push_back(0xF9400BE8u);                                              // out: ldr x8, [sp, #16]
    c.push_back(0xA8C307E0u);                                              // ldp  x0, x1, [sp], #48
    c.push_back(0xD65F03C0u);                                              // ret
    while (c.size() % 4) c.push_back(0xD503201Fu);
    const size_t data = c.size();
    c.push_back(0x3A786E74u);   // "tnx:"
    c.push_back(0x6B6F6F68u);   // "hook"
    c.push_back(0);             // NUL
    c.push_back(0x48584E54u);   // 'TNXH'
    u32 lo = 0, hi = 0;
    for (int i = 0; i < 4; ++i) lo |= static_cast<u32>(build[i]) << (8 * i), hi |= static_cast<u32>(build[4 + i]) << (8 * i);
    c.push_back(lo);
    c.push_back(hi);
    for (const auto& l : lits) {
        const u32 off = static_cast<u32>((data + l.second - l.first) * 4);
        if ((c[l.first] & 0x9F000000u) == 0x10000000u) c[l.first] |= ((off & 3) << 29) | (((off >> 2) & 0x7FFFF) << 5);   // adr
        else c[l.first] |= ((off / 4) & 0x7FFFF) << 5;                                                                 // ldr literal
    }
    while (c.size() * 4 < kReportSize) c.push_back(0xD503201Fu);
    return c;
}

void appendReport(std::vector<u32>& c, u64 cave, u64 report, u32 byte_off, s32 mask_imm) {
    if (!report) return;
    const u32 n = mask_imm >= 0 ? 6 : 5;   // past add, [mov], stp, bl, ldp
    c.push_back(0x54000001u | ((n & 0x7FFFF) << 5));                                    // b.ne past (was already set)
    c.push_back(0x91000000u | (byte_off << 10) | (9 << 5) | 9);                          // add  x9, x9, #byte
    if (mask_imm >= 0) c.push_back(0x52800000u | (static_cast<u32>(mask_imm) << 5) | 13);  // mov  w13, #mask
    c.push_back(0xA9BF7BFDu);                                                             // stp  x29, x30, [sp, #-16]!
    const u64 from = cave + c.size() * 4;
    c.push_back(0x94000000u | (static_cast<u32>((static_cast<s64>(report) - static_cast<s64>(from)) / 4) & 0x3FFFFFFu));   // bl report
    c.push_back(0xA8C17BFDu);                                                             // ldp  x29, x30, [sp], #16
}

// An Unreal name (xN = FName) read from the name pool, lowercased, with "_<number-1>" when it has a number,
// hashed like stringHash and looked up in the table. Only temporaries (x9-x17, s16, flags) are used. progress:
// skip calls whose s0 is below 100.0 (WriteAchievementProgress's percentage).
std::vector<u32> ueNameCaveCode(u64 cave, u64 counter, u64 bits, u64 blocks, u32 n, bool progress,
                                const std::vector<u32>& table, u32 displaced, u64 back, u64 report) {
    std::vector<u32> c;
    auto at = [&]() { return static_cast<s64>(c.size()); };
    auto imm19 = [](s64 words) { return (static_cast<u32>(words) & 0x7FFFF) << 5; };
    auto adrp = [&](u64 target, u32 rd) {
        const s64 page = static_cast<s64>((target & ~0xFFFull) - ((cave + c.size() * 4) & ~0xFFFull)) >> 12;
        c.push_back(0x90000000u | ((static_cast<u32>(page) & 3) << 29) | (((static_cast<u32>(page) >> 2) & 0x7FFFF) << 5) | rd);
        c.push_back(0x91000000u | (static_cast<u32>(target & 0xFFF) << 10) | (rd << 5) | rd);
    };
    const u32 bits_off = static_cast<u32>(bits - counter);
    std::vector<s64> to_done;   // branches to fix up: (index), all conditional on imm19
    adrp(counter, 9);
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    if (progress) {
        c.push_back(0x52A00000u | (0x42C8 << 5) | 14);                                   // mov  w14, #100.0f
        c.push_back(0x1E270000u | (14 << 5) | 16);                                       // fmov s16, w14
        c.push_back(0x1E202000u | (16 << 16));                                           // fcmp s0, s16
        to_done.push_back(at());
        c.push_back(0x5400000Bu);                                                        // b.lt done
    }
    adrp(blocks, 11);                                                                    // x11 = &Blocks[0]
    c.push_back(0x53107C00u | (n << 5) | 10);                                            // lsr  w10, wN, #16
    c.push_back(0x12003000u | (10 << 5) | 10);                                           // and  w10, w10, #0x1fff (8192 blocks)
    c.push_back(0xF8607800u | (10 << 16) | (11 << 5) | 11);                              // ldr  x11, [x11, x10, lsl #3]
    to_done.push_back(at());
    c.push_back(0xB4000000u | 11);                                                       // cbz  x11, done
    c.push_back(0x12003C00u | (n << 5) | 10);                                            // and  w10, wN, #0xffff
    c.push_back(0x8B000000u | (10 << 16) | (1 << 10) | (11 << 5) | 11);                  // add  x11, x11, x10, lsl #1
    c.push_back(0x78400400u | (2 << 12) | (11 << 5) | 10);                               // ldrh w10, [x11], #2
    c.push_back(0x12000000u | (10 << 5) | 15);                                           // and  w15, w10, #1
    c.push_back(0x53067C00u | (10 << 5) | 10);                                           // lsr  w10, w10, #6
    c.push_back(0x52800000u | (0x9DC5 << 5) | 12);                                      // mov  w12, #0x9dc5
    c.push_back(0x72A00000u | (0x811C << 5) | 12);                                      // movk w12, #0x811c, lsl #16
    c.push_back(0x52800000u | (0x0193 << 5) | 13);                                      // mov  w13, #0x193
    c.push_back(0x72A00000u | (0x0100 << 5) | 13);                                      // movk w13, #0x100, lsl #16
    auto mix = [&]() {
        c.push_back(0x4A000000u | (14 << 16) | (12 << 5) | 12);                          // eor  w12, w12, w14
        c.push_back(0x1B007C00u | (13 << 16) | (12 << 5) | 12);                          // mul  w12, w12, w13
    };
    const s64 loop = at();
    c.push_back(0);                                                                      // loop: cbz w10, number
    c.push_back(0x37000000u | (3 << 5) | 15);                                            // tbnz w15, #0, wide
    c.push_back(0x38400400u | (1 << 12) | (11 << 5) | 14);                               // ldrb w14, [x11], #1
    c.push_back(0x14000002u);                                                            // b    lower
    c.push_back(0x78400400u | (2 << 12) | (11 << 5) | 14);                               // wide: ldrh w14, [x11], #2
    c.push_back(0x51000000u | (0x41 << 10) | (14 << 5) | 16);                            // lower: sub w16, w14, #'A'
    c.push_back(0x71000000u | (25 << 10) | (16 << 5) | 31);                              // cmp  w16, #25
    c.push_back(0x54000000u | imm19(2) | 8);                                             // b.hi +2
    c.push_back(0x11000000u | (32 << 10) | (14 << 5) | 14);                              // add  w14, w14, #32
    mix();
    c.push_back(0x51000400u | (10 << 5) | 10);                                           // sub  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(loop - at()) & 0x3FFFFFFu));             // b    loop
    const s64 number = at();
    c[static_cast<size_t>(loop)] = 0x34000000u | imm19(number - loop) | 10;
    c.push_back(0xD360FC00u | (n << 5) | 10);                                            // lsr  x10, xN, #32
    const s64 no_number = at();
    c.push_back(0);                                                                      // cbz  w10, hashed
    c.push_back(0x51000400u | (10 << 5) | 10);                                           // sub  w10, w10, #1
    c.push_back(0x52800000u | (0x5F << 5) | 14);                                         // mov  w14, #'_'
    mix();
    c.push_back(0x52800020u | 16);                                                       // mov  w16, #1
    c.push_back(0x52800140u | 17);                                                       // mov  w17, #10
    const s64 pow = at();
    c.push_back(0x1B007C00u | (17 << 16) | (16 << 5) | 14);                              // pow: mul w14, w16, w17
    c.push_back(0x6B00001Fu | (10 << 16) | (14 << 5));                                   // cmp  w14, w10
    c.push_back(0x54000000u | imm19(3) | 8);                                             // b.hi digits
    c.push_back(0x2A0003E0u | (14 << 16) | 16);                                          // mov  w16, w14
    c.push_back(0x14000000u | (static_cast<u32>(pow - at()) & 0x3FFFFFFu));              // b    pow
    const s64 digits = at();
    c.push_back(0x1AC00800u | (16 << 16) | (10 << 5) | 14);                              // digits: udiv w14, w10, w16
    c.push_back(0x1B008000u | (16 << 16) | (10 << 10) | (14 << 5) | 10);                 // msub w10, w14, w16, w10
    c.push_back(0x11000000u | (0x30 << 10) | (14 << 5) | 14);                            // add  w14, w14, #'0'
    mix();
    c.push_back(0x1AC00800u | (17 << 16) | (16 << 5) | 16);                              // udiv w16, w16, w17
    c.push_back(0x35000000u | imm19(digits - at()) | 16);                                // cbnz w16, digits
    const s64 hashed = at();
    c[static_cast<size_t>(no_number)] = 0x34000000u | imm19(hashed - no_number) | 10;
    if (bits_off >= 8) c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 12);            // str  w12, [x9, #4]
    const s64 adr = at();
    c.push_back(0);                                                                      // adr  x11, table
    c.push_back(0x52800000u | 10);                                                       // mov  w10, #0
    const s64 find = at();
    c.push_back(0x71000000u | (static_cast<u32>(table.size()) << 10) | (10 << 5) | 31);  // find: cmp w10, #N
    to_done.push_back(at());
    c.push_back(0x54000002u);                                                            // b.hs done
    c.push_back(0xB8605800u | (10 << 16) | (11 << 5) | 14);                              // ldr  w14, [x11, w10, uxtw #2]
    c.push_back(0x6B000000u | (12 << 16) | (14 << 5) | 31);                              // cmp  w14, w12
    c.push_back(0x54000000u | imm19(3));                                                 // b.eq found
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(find - at()) & 0x3FFFFFFu));             // b    find
    c.push_back(0x53037C00u | (10 << 5) | 13);                                           // found: lsr w13, w10, #3
    c.push_back(0x8B000000u | (13 << 16) | (9 << 5) | 9);                                // add  x9, x9, x13
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 14);                         // ldrb w14, [x9, #bits]
    c.push_back(0x12000800u | (10 << 5) | 15);                                           // and  w15, w10, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (15 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w15
    if (report) c.push_back(tstMask(14));                                                // tst  w14, w13
    c.push_back(0x2A000000u | (13 << 16) | (14 << 5) | 14);                              // orr  w14, w14, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 14);                         // strb w14, [x9, #bits]
    appendReport(c, cave, report, bits_off);
    const s64 done = at();
    for (s64 i : to_done) c[static_cast<size_t>(i)] |= imm19(done - i);
    appendMoved(c, cave, displaced, back - 4, back);                                     // the moved instruction, b back
    if (c.size() % 2) c.push_back(0xD503201Fu);                                          // nop: table 8-aligned
    const s64 off = (at() - adr) * 4;
    c[static_cast<size_t>(adr)] = 0x10000000u | ((static_cast<u32>(off) & 3) << 29) | (((static_cast<u32>(off) >> 2) & 0x7FFFF) << 5) | 11;
    for (u32 h : table) c.push_back(h);
    return c;
}

// The table hash of an id for ueNameCaveCode: lowercase ASCII, then stringHash.
u32 ueNameHash(std::string id) {
    for (char& ch : id) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
    }
    return stringHash(id);
}

std::vector<NamedEnum> unrealAchievementEnums(const std::string& main_nso, std::string& why) {
    std::vector<NamedEnum> out;
    Image img;
    if (!loadImage(main_nso, img, why)) return out;
    std::vector<UeEnum> enums;
    std::vector<UeFunction> functions;
    unrealReflection(img, enums, functions);
    std::vector<std::string> log;
    for (auto& e : ueAchievementEnums(enums, log)) out.push_back(NamedEnum{e.name, e.members});
    return out;
}

bool pcRelative(u32 i);

// The function's first instruction, replayed in the cave and followed by the branch back. A PC-relative one is
// rebuilt for its new address: adrp (new page), adr (adrp + add), a literal load (adrp + ldr), b / bl (to the same
// target), and a conditional branch (cbz / cbnz / tbz / tbnz / b.cond) as "if taken skip the way back, b target".
// At most 3 instructions before the branch back.
namespace {

u32 branchTo(u64 from, u64 to, u32 op) {   // b / bl
    return op | (static_cast<u32>((static_cast<s64>(to) - static_cast<s64>(from)) / 4) & 0x3FFFFFFu);
}

u32 adrpTo(u64 from, u64 target, u32 rd) {
    const s64 n = (static_cast<s64>(target & ~0xFFFull) - static_cast<s64>(from & ~0xFFFull)) / 4096;
    return 0x90000000u | ((static_cast<u32>(n) & 3) << 29) | (((static_cast<u32>(n) >> 2) & 0x7FFFF) << 5) | rd;
}

s64 signExtend(u64 v, u32 bits) {
    const u64 m = 1ull << (bits - 1);
    return static_cast<s64>((v ^ m) - m);
}

} // namespace

bool isCondBranch(u32 i) {   // cbz / cbnz / tbz / tbnz / b.cond
    return (i & 0xFF000010u) == 0x54000000u || (i & 0x7E000000u) == 0x34000000u || (i & 0x7E000000u) == 0x36000000u;
}

// Where a conditional branch at `from` jumps to.
u64 condTarget(u32 i, u64 from) {
    if ((i & 0x7E000000u) == 0x36000000u) return static_cast<u64>(static_cast<s64>(from) + signExtend((i >> 5) & 0x3FFF, 14) * 4);
    return static_cast<u64>(static_cast<s64>(from) + signExtend((i >> 5) & 0x7FFFF, 19) * 4);
}

// Can `i` be replayed elsewhere?
bool movable(u32 i) {
    if (!pcRelative(i)) return true;
    if ((i & 0x1F000000u) == 0x10000000u) return true;                       // adr / adrp
    if ((i & 0x7C000000u) == 0x14000000u) return true;                       // b / bl
    if ((i & 0xFE1F0000u) == 0xD61F0000u) return true;                       // br / blr / ret: by register
    if (isCondBranch(i)) return true;
    // ldr wN / xN / ldrsw xN (literal): through the destination register.
    const u32 opc = i >> 30;
    return (i & 0x3B000000u) == 0x18000000u && ((i >> 26) & 1) == 0 && opc <= 2;
}

void appendMoved(std::vector<u32>& c, u64 cave, u32 i, u64 from, u64 back) {
    auto at = [&] { return cave + c.size() * 4; };
    const u32 rd = i & 31;
    if ((i & 0x9F000000u) == 0x90000000u) {                                  // adrp
        const s64 imm = signExtend(((i >> 29) & 3) | (((i >> 5) & 0x7FFFF) << 2), 21);
        c.push_back(adrpTo(at(), static_cast<u64>(static_cast<s64>(from & ~0xFFFull) + imm * 4096), rd));
    } else if ((i & 0x9F000000u) == 0x10000000u) {                           // adr
        const u64 target = static_cast<u64>(static_cast<s64>(from) + signExtend(((i >> 29) & 3) | (((i >> 5) & 0x7FFFF) << 2), 21));
        c.push_back(adrpTo(at(), target, rd));
        c.push_back(0x91000000u | (static_cast<u32>(target & 0xFFF) << 10) | (rd << 5) | rd);   // add xN, xN, #lo12
    } else if ((i & 0x7C000000u) == 0x14000000u) {                           // b / bl
        const u64 target = static_cast<u64>(static_cast<s64>(from) + signExtend(i & 0x3FFFFFFu, 26) * 4);
        c.push_back(branchTo(at(), target, i & 0xFC000000u));
        if (!(i & 0x80000000u)) return;                                       // b: never comes back
    } else if ((i & 0x3B000000u) == 0x18000000u && ((i >> 26) & 1) == 0) {   // ldr (literal)
        const u64 target = static_cast<u64>(static_cast<s64>(from) + signExtend((i >> 5) & 0x7FFFF, 19) * 4);
        const u32 opc = i >> 30;   // 0 ldr w, 1 ldr x, 2 ldrsw x
        c.push_back(adrpTo(at(), target, rd));
        c.push_back(0x91000000u | (static_cast<u32>(target & 0xFFF) << 10) | (rd << 5) | rd);   // add xN, xN, #lo12
        c.push_back((opc == 0 ? 0xB9400000u : opc == 1 ? 0xF9400000u : 0xB9800000u) | (rd << 5) | rd);   // ldr [xN]
    } else if (isCondBranch(i)) {                                             // taken: skip the way back
        const u64 target = condTarget(i, from);
        u32 k;
        if ((i & 0x7E000000u) == 0x36000000u) k = (i & ~(0x3FFFu << 5)) | (2u << 5);       // tbz / tbnz +8
        else k = (i & ~(0x7FFFFu << 5)) | (2u << 5);                                         // cbz / cbnz / b.cond +8
        c.push_back(k);
        c.push_back(branchTo(at(), back, 0x14000000u));
        c.push_back(branchTo(at(), target, 0x14000000u));
        return;
    } else {
        c.push_back(i);
    }
    c.push_back(branchTo(at(), back, 0x14000000u));
}

bool pcRelative(u32 i) {
    return (i & 0x1F000000u) == 0x10000000u ||   // ADR / ADRP
           (i & 0x7C000000u) == 0x14000000u ||   // B / BL
           (i & 0xFF000010u) == 0x54000000u ||   // B.cond
           (i & 0x7E000000u) == 0x34000000u ||   // CBZ / CBNZ
           (i & 0x7E000000u) == 0x36000000u ||   // TBZ / TBNZ
           (i & 0x3B000000u) == 0x18000000u ||   // LDR (literal)
           (i & 0xFE1F0000u) == 0xD61F0000u;     // BR / BLR / RET
}

// x9-x13 and the flags are free at a function's entry (AAPCS64 temporaries), so the cave needs no stack.
std::vector<u32> caveCode(u64 cave, u64 counter, u64 bits, u32 a, u32 limit, u32 displaced, u64 back, u64 report) {
    std::vector<u32> c;
    const s64 page = static_cast<s64>((counter & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
    const u32 immlo = static_cast<u32>(page) & 3, immhi = (static_cast<u32>(page) >> 2) & 0x7FFFF;
    const u32 bits_off = static_cast<u32>(bits - counter);   // 4
    c.push_back(0x90000000u | (immlo << 29) | (immhi << 5) | 9);                          // adrp x9, counter
    c.push_back(0x91000000u | (static_cast<u32>(counter & 0xFFF) << 10) | (9 << 5) | 9);  // add  x9, x9, :lo12:counter
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000000u | (1 << 10) | (10 << 5) | 10);                               // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    c.push_back(0x71000000u | (limit << 10) | (a << 5) | 31);                            // cmp  wA, #limit
    c.push_back(0x54000000u | ((report ? 15u : 9u) << 5) | 2);                           // b.hs done
    c.push_back(0x53000000u | (3 << 16) | (31 << 10) | (a << 5) | 10);                   // lsr  w10, wA, #3
    c.push_back(0x8B000000u | (10 << 16) | (9 << 5) | 9);                                // add  x9, x9, x10
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 11);                         // ldrb w11, [x9, #4]
    c.push_back(0x12000800u | (a << 5) | 12);                                            // and  w12, wA, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (12 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w12
    if (report) c.push_back(tstMask(11));                                                // tst  w11, w13
    c.push_back(0x2A000000u | (13 << 16) | (11 << 5) | 11);                              // orr  w11, w11, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 11);                         // strb w11, [x9, #4]
    appendReport(c, cave, report, bits_off);
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    return c;
}

std::vector<u32> midCaveCode(u64 cave, u64 counter, u64 bits, u32 a, u32 limit, u32 displaced, u64 back, u64 report) {
    auto pair = [](u32 base, u32 r1, u32 off) { return base | ((off / 8) << 15) | ((r1 + 1) << 10) | (31u << 5) | r1; };
    std::vector<u32> c;
    c.push_back(0xD10183FFu);                                   // sub  sp, sp, #0x60
    for (u32 k = 0; k < 5; ++k) c.push_back(pair(0xA9000000u, 8 + 2 * k, 16 * k));   // stp x8+2k, x9+2k, [sp, #16k]
    c.push_back(0xD53B4209u);                                   // mrs  x9, nzcv
    c.push_back(0xF9000000u | (10u << 10) | (31u << 5) | 9);    // str  x9, [sp, #80]
    const size_t saved = c.size();
    // The plain cave, placed after the saves; its last two words (the moved instruction, b back) are replaced: its
    // "done" branch lands where they were, now the restores.
    std::vector<u32> body = caveCode(cave + saved * 4, counter, bits, a, limit, displaced, back, report);
    body.resize(body.size() - 2);
    c.insert(c.end(), body.begin(), body.end());
    c.push_back(0xF9400000u | (10u << 10) | (31u << 5) | 9);    // ldr  x9, [sp, #80]
    c.push_back(0xD51B4209u);                                   // msr  nzcv, x9
    for (u32 k = 5; k-- > 0;) c.push_back(pair(0xA9400000u, 8 + 2 * k, 16 * k));    // ldp
    c.push_back(0x910183FFu);                                   // add  sp, sp, #0x60
    appendMoved(c, cave, displaced, back - 4, back);            // the moved instruction, b back
    return c;
}

// FNV-1a over the UTF-16 code units of an id, as the string cave computes it from a System.String.
u32 stringHash(const std::string& utf8) {
    u32 h = 0x811C9DC5u;
    for (size_t i = 0; i < utf8.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        u32 cp = c, n = 1;
        if (c >= 0xF0 && i + 3 < utf8.size()) cp = ((c & 7u) << 18) | ((utf8[i + 1] & 0x3Fu) << 12) | ((utf8[i + 2] & 0x3Fu) << 6) | (utf8[i + 3] & 0x3Fu), n = 4;
        else if (c >= 0xE0 && i + 2 < utf8.size()) cp = ((c & 15u) << 12) | ((utf8[i + 1] & 0x3Fu) << 6) | (utf8[i + 2] & 0x3Fu), n = 3;
        else if (c >= 0xC0 && i + 1 < utf8.size()) cp = ((c & 31u) << 6) | (utf8[i + 1] & 0x3Fu), n = 2;
        i += n;
        auto unit = [&](u32 u) { h = (h ^ u) * 0x01000193u; };
        if (cp >= 0x10000) {
            cp -= 0x10000;
            unit(0xD800 + (cp >> 10));
            unit(0xDC00 + (cp & 0x3FF));
        } else {
            unit(cp);
        }
    }
    return h;
}

// String ids: x<a> is a System.String* (length at +0x10, UTF-16 at +0x14). Its hash is looked up in the table
// that follows the code; found at index i -> bit i. The last hash seen is kept at counter + 4 (to debug ids).
// Where the call counter (u32), the last name's hash (u32, by name only) and the bits go in the free memory after
// .bss (only up to the end of its page). Roomiest layout first: 16-byte aligned with the hash; then 4-byte
// aligned; then, by name, without the hash (a debugging aid: the check then can't name the last call). The
// first that holds every bit wins, else the most compact one, and the caller keeps what fits.
void addCheck(Result& r, const std::string& name, bool ok, const std::string& detail) {
    for (auto& c : r.checks) {
        if (c.name == name) {   // the latest word on it
            c.ok = ok;
            c.detail = detail;
            r.log.push_back(std::string("check ") + name + ": " + (ok ? "ok" : "FAILED") + ", " + detail);
            return;
        }
    }
    r.checks.push_back(Check{name, ok, detail});
    r.log.push_back(std::string("check ") + name + ": " + (ok ? "ok" : "FAILED") + ", " + detail);
}

void summarize(Result& r) {
    size_t pcrel = 0, uncalled = 0;
    for (const auto& l : r.log) {
        pcrel += l.find("starts with a PC-relative instruction") != std::string::npos;
        uncalled += l.find("nothing calls it on Switch") != std::string::npos;
    }
    if (pcrel) {
        addCheck(r, "first instruction", !r.hooks.empty(),
                 std::to_string(pcrel) + " candidate(s) left out: unsupported PC-relative first instruction (refused, not guessed)");
    }
    if (uncalled) addCheck(r, "callers", !r.hooks.empty(), std::to_string(uncalled) + " candidate(s) left out: 0 callers on Switch");
    if (!r.ok && r.why.find("after .text") != std::string::npos) addCheck(r, "code room", false, r.why);
    if (!r.ok && r.why.find(".bss") != std::string::npos) {
        bool have = false;
        for (const auto& c : r.checks) have |= c.name == "memory after .bss";
        if (!have) addCheck(r, "memory after .bss", false, r.why);
    }
    if (r.ok) {
        std::string where;
        for (const auto& h : r.hooks) where += (where.empty() ? "" : ", ") + hexOf(h.address);
        addCheck(r, "hook", true, std::to_string(r.hooks.size()) + " function(s) at " + where);
    }
}

// The memory check of a layout: bytes free after .bss, bytes needed.
static bool ramCheck(Result& r, u64 mapped, u64 nbits, bool by_name) {
    const u64 need = (r.bits - r.counter) + (nbits + 7) / 8;
    const u64 have = mapped > r.counter ? mapped - r.counter : 0;
    const bool ok = need <= have;
    addCheck(r, "memory after .bss", ok,
             std::to_string(have) + " bytes free, " + std::to_string(need) + " needed (counter" +
                 (r.bits - r.counter >= 8 && by_name ? " + last-name hash" : "") + " + " + std::to_string(nbits) + " bits)");
    return ok;
}

struct RamPlan {
    u64 counter = 0, bits = 0;
    bool hash = false;
    u64 room_bits = 0;
    std::string note;
};
static RamPlan planRam(u64 bss_end, u64 mapped, bool by_name, u64 nbits) {
    const u64 a16 = (bss_end + 15) & ~15ull, a4 = (bss_end + 3) & ~3ull;
    struct Opt {
        u64 start;
        bool hash;
        const char* note;
    };
    std::vector<Opt> opts = {{a16, by_name, ""}};
    if (a4 != a16) opts.push_back({a4, by_name, "tight memory after .bss: counter on a 4-byte boundary"});
    if (by_name) opts.push_back({a4, false, "tight memory after .bss: counter on a 4-byte boundary, no last-name hash"});
    RamPlan best;
    for (const auto& o : opts) {
        RamPlan p;
        p.counter = o.start;
        p.hash = o.hash;
        p.bits = o.start + (o.hash ? 8 : 4);
        p.room_bits = mapped > p.bits ? (mapped - p.bits) * 8 : 0;
        p.note = o.note;
        best = p;
        if (p.room_bits >= nbits) break;
    }
    return best;
}

std::vector<u32> stringCaveCode(u64 cave, u64 counter, u64 bits, u32 a, const std::vector<u32>& table, u32 displaced,
                                u64 back, s32 field, s32 require_true, u64 report) {
    std::vector<u32> c;
    const s64 page = static_cast<s64>((counter & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
    const u32 immlo = static_cast<u32>(page) & 3, immhi = (static_cast<u32>(page) >> 2) & 0x7FFFF;
    const u32 bits_off = static_cast<u32>(bits - counter);   // 8
    auto at = [&]() { return static_cast<s64>(c.size()); };
    auto imm19 = [](s64 words) { return (static_cast<u32>(words) & 0x7FFFF) << 5; };
    c.push_back(0x90000000u | (immlo << 29) | (immhi << 5) | 9);                          // adrp x9, counter
    c.push_back(0x91000000u | (static_cast<u32>(counter & 0xFFF) << 10) | (9 << 5) | 9);  // add  x9, x9, :lo12:counter
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    s64 cbz_object = -1, too_long = -1, cbz_false = -1;
    if (require_true >= 0) {   // OnAcquired(bool): only when it's true
        cbz_false = at();
        c.push_back(0x34000000u | static_cast<u32>(require_true));                       // cbz  wR, done
    }
    if (field >= 0) {   // an object: its id string from the field (x16 is free at a function's entry)
        cbz_object = at();
        c.push_back(0);                                                                  // cbz  xA, done
        c.push_back(0xF9400000u | ((static_cast<u32>(field) / 8) << 10) | (a << 5) | 16); // ldr  x16, [xA, #field]
        a = 16;
    }
    const s64 cbz_null = at();
    c.push_back(0);                                                                      // cbz  xA, done
    c.push_back(0xB9400000u | (4 << 10) | (a << 5) | 10);                                // ldr  w10, [xA, #0x10]
    if (field >= 0) {   // not a string after all: no endless loop
        c.push_back(0x71000000u | (256 << 10) | (10 << 5) | 31);                         // cmp  w10, #256
        too_long = at();
        c.push_back(0);                                                                  // b.hi done
    }
    c.push_back(0x91000000u | (0x14 << 10) | (a << 5) | 11);                             // add  x11, xA, #0x14
    c.push_back(0x52800000u | (0x9DC5 << 5) | 12);                                      // mov  w12, #0x9dc5
    c.push_back(0x72A00000u | (0x811C << 5) | 12);                                      // movk w12, #0x811c, lsl #16
    c.push_back(0x52800000u | (0x0193 << 5) | 13);                                      // mov  w13, #0x193
    c.push_back(0x72A00000u | (0x0100 << 5) | 13);                                      // movk w13, #0x100, lsl #16
    const s64 loop = at();
    c.push_back(0);                                                                      // loop: cbz w10, hashed
    c.push_back(0x78400400u | (2 << 12) | (11 << 5) | 14);                               // ldrh w14, [x11], #2
    c.push_back(0x4A000000u | (14 << 16) | (12 << 5) | 12);                              // eor  w12, w12, w14
    c.push_back(0x1B000000u | (13 << 16) | (31 << 10) | (12 << 5) | 12);                 // mul  w12, w12, w13
    c.push_back(0x51000400u | (10 << 5) | 10);                                           // sub  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(loop - at()) & 0x3FFFFFFu));             // b    loop
    const s64 hashed = at();
    c[static_cast<size_t>(loop)] = 0x34000000u | imm19(hashed - loop) | 10;
    if (bits_off >= 8) c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 12);            // str  w12, [x9, #4]
    const s64 adr = at();
    c.push_back(0);                                                                      // adr  x11, table
    c.push_back(0x52800000u | 10);                                                       // mov  w10, #0
    const s64 find = at();
    c.push_back(0x71000000u | (static_cast<u32>(table.size()) << 10) | (10 << 5) | 31);  // find: cmp w10, #N
    const s64 bhs = at();
    c.push_back(0);                                                                      // b.hs done
    c.push_back(0xB8605800u | (10 << 16) | (11 << 5) | 14);                              // ldr  w14, [x11, w10, uxtw #2]
    c.push_back(0x6B000000u | (12 << 16) | (14 << 5) | 31);                              // cmp  w14, w12
    c.push_back(0x54000000u | imm19(3));                                                 // b.eq found
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(find - at()) & 0x3FFFFFFu));             // b    find
    c.push_back(0x53037C00u | (10 << 5) | 13);                                           // found: lsr w13, w10, #3
    c.push_back(0x8B000000u | (13 << 16) | (9 << 5) | 9);                                // add  x9, x9, x13
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 14);                         // ldrb w14, [x9, #8]
    c.push_back(0x12000800u | (10 << 5) | 15);                                           // and  w15, w10, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (15 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w15
    if (report) c.push_back(tstMask(14));                                                // tst  w14, w13
    c.push_back(0x2A000000u | (13 << 16) | (14 << 5) | 14);                              // orr  w14, w14, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 14);                         // strb w14, [x9, #8]
    appendReport(c, cave, report, bits_off);
    const s64 done = at();
    c[static_cast<size_t>(cbz_null)] = 0xB4000000u | imm19(done - cbz_null) | a;
    if (cbz_object >= 0) c[static_cast<size_t>(cbz_object)] = 0xB4000000u | imm19(done - cbz_object) | (c[static_cast<size_t>(cbz_object) + 1] >> 5 & 31);
    if (too_long >= 0) c[static_cast<size_t>(too_long)] = 0x54000008u | imm19(done - too_long);
    if (cbz_false >= 0) c[static_cast<size_t>(cbz_false)] |= imm19(done - cbz_false);
    c[static_cast<size_t>(bhs)] = 0x54000002u | imm19(done - bhs);
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    if (c.size() % 2) c.push_back(0xD503201Fu);                                          // nop: table 8-aligned
    const s64 table_at = at();
    const s64 off = (table_at - adr) * 4;
    c[static_cast<size_t>(adr)] = 0x10000000u | ((static_cast<u32>(off) & 3) << 29) | (((static_cast<u32>(off) >> 2) & 0x7FFFF) << 5) | 11;
    for (u32 h : table) c.push_back(h);
    return c;
}

static u64 unityCodeOf(const Image& img, const il2cpp::Metadata& md, const il2cpp::MethodDef& m, std::string& reason);

// ---- Resync: the game's own "send the achievements already earned" method ------------------------------------
// PC and console builds often resend every earned achievement when the save loads (Steam missed one, a new PC):
// that's why Goldberg shows old achievements. Some Switch ports keep that method but never call it (Cocoon's
// StartupSequence.SyncAchievementUnlockState). The hook then calls it itself: from a method of its parameter's
// type (whose x0 is the object it needs), on that method's 16th, 256th, 4096th... run, so after the save has
// loaded. Each unlock it resends goes through the unlock hooks, which set their bits as for a new one.

namespace {

// Whether x0 may be read before it's written, on any path from `code` (conservative: unsure counts as read).
bool readsX0(const Image& img, u64 code, int depth = 0) {
    std::vector<u64> todo{code};
    std::set<u64> seen;
    const u64 end = img.text_off + img.text_size;
    while (!todo.empty()) {
        u64 a = todo.back();
        todo.pop_back();
        for (int n = 0; n < 256; ++n, a += 4) {
            if (a < img.text_off || a >= end || !seen.insert(a).second) break;
            if (seen.size() > 2048) return true;
            const u32 i = img.rd32(a);
            const u32 rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
            if ((i & 0xFC000000u) == 0x14000000u) {                              // b
                todo.push_back(static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4));
                break;
            }
            if ((i & 0xFC000000u) == 0x94000000u) {                               // bl: x0 may be its argument
                const u64 t = static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4);
                if (depth >= 3 || readsX0(img, t, depth + 1)) return true;
                break;                                                            // and x0 is clobbered after it
            }
            if (i == 0xD65F03C0u) break;                                          // ret
            if ((i & 0xFE1F0000u) == 0xD61F0000u) return true;                    // br / blr
            if ((i & 0x7E000000u) == 0x34000000u || (i & 0x7E000000u) == 0x36000000u) {   // cbz / tbz ...
                if (rd == 0) return true;
                todo.push_back(condTarget(i, a));
                continue;
            }
            if ((i & 0xFF000010u) == 0x54000000u) {                               // b.cond
                todo.push_back(condTarget(i, a));
                continue;
            }
            if ((i & 0xFFC00000u) == 0xD5000000u) continue;                       // system, hints
            if ((i & 0x3B000000u) == 0x18000000u) {                               // ldr (literal)
                if (!((i >> 26) & 1) && rd == 0) break;
                continue;
            }
            if ((i & 0x0A000000u) == 0x08000000u) {                               // loads and stores
                const bool simd = (i >> 26) & 1;
                const bool pair = (i & 0x3A000000u) == 0x28000000u;
                const bool single = (i & 0x3A000000u) == 0x38000000u;          // ldr / str, every addressing form
                if (!pair && !single) return true;                              // exclusives: unsure
                if (single && (i & 0x3B200C00u) == 0x38200000u) return true;    // atomics: unsure
                const bool load = pair ? ((i >> 22) & 1) : ((i >> 22) & 3) != 0;
                if (rn == 0) return true;
                if ((i & 0x3B200C00u) == 0x38200800u && rm == 0) return true;   // register offset
                const u32 rt2 = (i >> 10) & 31;
                if (simd) continue;
                if (!load && (rd == 0 || (pair && rt2 == 0))) return true;
                if (load && (rd == 0 || (pair && rt2 == 0))) break;              // written
                continue;
            }
            if ((i & 0x1C000000u) == 0x10000000u) {                               // data processing, immediate
                if ((i & 0x1F000000u) == 0x10000000u) {                           // adr / adrp
                    if (rd == 0) break;
                    continue;
                }
                if ((i & 0x1F800000u) == 0x12800000u) {                           // movn / movz / movk
                    if (rd == 0) {
                        if (((i >> 29) & 3) == 3) return true;
                        break;
                    }
                    continue;
                }
                if (rn == 0) return true;
                if ((i & 0x1F800000u) == 0x13800000u && rm == 0) return true;   // extr
                const bool sets_flags_only = ((i & 0x1F000000u) == 0x11000000u || (i & 0x1F800000u) == 0x12000000u) &&
                                             ((i >> 29) & 1) && rd == 31;
                if (rd == 0 && !sets_flags_only) break;
                continue;
            }
            if ((i & 0x0E000000u) == 0x0A000000u) {                               // data processing, register
                if (rn == 0) return true;
                const bool one_source = (i & 0x5FE00000u) == 0x5AC00000u;
                const bool ccmp_imm = (i & 0x1FE00800u) == 0x1A400800u;
                const bool ccmp = (i & 0x1FE00000u) == 0x1A400000u;
                if (!one_source && !ccmp_imm && rm == 0) return true;
                if ((i & 0x1F000000u) == 0x1B000000u && ((i >> 10) & 31) == 0) return true;   // madd ... Ra
                if (rd == 0 && !ccmp) break;
                continue;
            }
            if ((i & 0x0E000000u) == 0x0E000000u) {                               // FP / SIMD
                if (rn == 0) return true;   // maybe from x0 (fmov, dup, ins): unsure
                continue;
            }
            return true;
        }
    }
    return false;
}

// Calls and tail calls reachable from `code` in its own body (branches followed, at most `limit` instructions).
std::set<u64> callsFrom(const Image& img, u64 code, size_t limit) {
    std::set<u64> out, seen;
    std::vector<u64> todo{code};
    const u64 end = img.text_off + img.text_size;
    while (!todo.empty() && seen.size() < limit) {
        u64 a = todo.back();
        todo.pop_back();
        for (; a >= img.text_off && a < end && seen.insert(a).second && seen.size() < limit; a += 4) {
            const u32 i = img.rd32(a);
            if ((i & 0x7C000000u) == 0x14000000u) {
                const u64 t = static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4);
                if (i & 0x80000000u) {
                    out.insert(t);
                    continue;
                }
                if (t >= code && t < code + 0x4000) todo.push_back(t);   // a branch in the function
                else out.insert(t);                                      // a tail call
                break;
            }
            if ((i & 0xFE1F0000u) == 0xD61F0000u) break;                // ret / br
            if ((i & 0x7E000000u) == 0x34000000u || (i & 0x7E000000u) == 0x36000000u || (i & 0xFF000010u) == 0x54000000u) {
                todo.push_back(condTarget(i, a));
            }
        }
    }
    return out;
}

// The trigger's cave: count its runs in the u32 at `state`; on the 16th, 256th, 4096th... (not while the resync
// is running: the u32 at state + 4), save x0-x8, count the call (u32 at state + 8), call the resync with the
// arguments `moves` sets, restore. A resync that never returns (it threw, or crashed the game) leaves state + 4 at
// 1: the cave never calls it again, and the check shows calls started vs. returned.
std::vector<u32> resyncCaveCode(u64 cave, u64 state, u64 resync, const std::vector<u32>& moves, u32 displaced, u64 back) {
    std::vector<u32> c;
    std::vector<size_t> to_done;
    auto at = [&] { return cave + c.size() * 4; };
    auto state_addr = [&] {
        c.push_back(adrpTo(at(), state, 9));
        c.push_back(0x91000000u | (static_cast<u32>(state & 0xFFF) << 10) | (9 << 5) | 9);   // add x9, x9, :lo12:state
    };
    state_addr();
    c.push_back(0xB9400000u | (1 << 10) | (9 << 5) | 10);    // ldr  w10, [x9, #4]
    to_done.push_back(c.size());
    c.push_back(0x35000000u | 10);                           // cbnz w10, done
    c.push_back(0xB9400000u | (9 << 5) | 10);                // ldr  w10, [x9]
    c.push_back(0x11000000u | (1 << 10) | (10 << 5) | 10);   // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                // str  w10, [x9]
    c.push_back(0x51000000u | (1 << 10) | (10 << 5) | 11);   // sub  w11, w10, #1
    c.push_back(0x6A000000u | (11 << 16) | (10 << 5) | 31);  // tst  w10, w11: a power of two
    to_done.push_back(c.size());
    c.push_back(0x54000000u | 1);                            // b.ne done
    c.push_back(0x7200E15Fu);                                // tst  w10, #0x11111111: of 16
    to_done.push_back(c.size());
    c.push_back(0x54000000u | 0);                            // b.eq done
    c.push_back(0x71000000u | (16 << 10) | (10 << 5) | 31);  // cmp  w10, #16
    to_done.push_back(c.size());
    c.push_back(0x54000000u | 3);                            // b.lo done
    c.push_back(0xA9800000u | (0x74u << 15) | (30 << 10) | (31 << 5) | 29);   // stp x29, x30, [sp, #-96]!
    c.push_back(0x910003FDu);                                                // mov x29, sp
    for (u32 k = 0; k < 4; ++k) {
        c.push_back(0xA9000000u | (((16 + 16 * k) / 8) << 15) | ((2 * k + 1) << 10) | (31 << 5) | (2 * k));   // stp x2k, x2k+1
    }
    c.push_back(0xF9000000u | (10 << 10) | (31 << 5) | 8);  // str  x8, [sp, #80]
    c.push_back(0xB9400000u | (2 << 10) | (9 << 5) | 10);    // ldr  w10, [x9, #8]
    c.push_back(0x11000400u | (10 << 5) | 10);               // add  w10, w10, #1
    c.push_back(0xB9000000u | (2 << 10) | (9 << 5) | 10);    // str  w10, [x9, #8]: calls started
    c.push_back(0x5280002Au);                                // mov  w10, #1
    c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 10);    // str  w10, [x9, #4]: running (stays 1 if it never returns)
    for (u32 m : moves) c.push_back(m);
    c.push_back(branchTo(at(), resync, 0x94000000u));        // bl   resync
    state_addr();
    c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 31);    // str  wzr, [x9, #4]
    for (u32 k = 0; k < 4; ++k) {
        c.push_back(0xA9400000u | (((16 + 16 * k) / 8) << 15) | ((2 * k + 1) << 10) | (31 << 5) | (2 * k));   // ldp x2k, x2k+1
    }
    c.push_back(0xF9400000u | (10 << 10) | (31 << 5) | 8);  // ldr  x8, [sp, #80]
    c.push_back(0xA8C00000u | (12u << 15) | (30 << 10) | (31 << 5) | 29);    // ldp x29, x30, [sp], #96
    const size_t done = c.size();
    for (size_t k : to_done) c[k] |= static_cast<u32>((done - k) & 0x7FFFF) << 5;
    appendMoved(c, cave, displaced, back - 4, back);
    return c;
}

// Il2CppMetadataRegistration {..., typesCount, types, methodSpecsCount, methodSpecs, fieldOffsetsCount, fieldOffsets,
// typeDefinitionsSizesCount, typeDefinitionsSizes, [metadataUsagesCount, metadataUsages up to v26]}, found by its two
// counts equal to the metadata's type count: the address of its typeDefinitionsSizes field, 0 when not found.
u64 metadataRegistration(const Image& img, const Relocs& rel, u64 types) {
    if (types == 0) return 0;
    for (const auto& r : img.relative) {
        const u64 at = r.first;
        if (at >= 56 && img.rd64(at - 8) == types && img.rd64(at - 24) == types && rel.at(at - 16) && rel.at(at - 48)) return at;
    }
    return 0;
}

// Offset of field `k` (in its type's own fields) of metadata type `t`, from fieldOffsets[t] (one int32 array per
// type, object header included); -1 when unknown.
s32 fieldOffset(const Image& img, const Relocs& rel, u64 reg, size_t t, size_t k) {
    if (!reg) return -1;
    const u64 offsets = rel.at(reg - 16);
    const u64 p = offsets ? rel.at(offsets + 8ull * t) : 0;
    if (!p || p + 4ull * k + 4 > img.mem.size()) return -1;
    const s32 off = static_cast<s32>(img.rd32(p + 4ull * k));
    return off >= 16 && off < 0x10000 ? off : -1;
}

// The binary's Il2CppType `i`: its type byte (0x0E string) and attributes (0x10 static); false when unknown.
bool binaryType(const Image& img, const Relocs& rel, u64 reg, s32 i, u8& kind, u16& attrs) {
    if (!reg || i < 0 || static_cast<u64>(i) >= img.rd64(reg - 56)) return false;
    const u64 e = rel.at(rel.at(reg - 48) + 8ull * static_cast<u64>(i));
    if (!e || e + 12 > img.mem.size()) return false;
    attrs = static_cast<u16>(img.rd32(e + 8) & 0xFFFF);
    kind = img.mem[e + 10];
    return true;
}

// Static value of x`reg` just before `at` (at most `n` instructions back): adrp (its page), add #imm, mov, a load of a
// relocated pointer (a GOT entry). With `slot`, the first load into `reg` gives its address instead (a slot filled at
// run time, not relocated). Calls end the search unless the register is callee-saved (x19-x28).
bool valueBefore(const Image& img, const Relocs& rel, u64 at, u32 reg, int n, bool slot, int depth, u64& out) {
    if (depth > 4) return false;
    for (int k = 1; k <= n; ++k) {
        const u64 a = at - 4ull * k;
        if (a < img.text_off) return false;
        const u32 i = img.rd32(a);
        if ((i & 0xFE1F0000u) == 0xD61F0000u || (i & 0xFC000000u) == 0x14000000u) return false;   // ret / br / blr, b
        if ((i & 0xFC000000u) == 0x94000000u) {                                                      // bl
            if (reg < 19 || reg > 28) return false;
            continue;
        }
        const bool ldst = (i & 0x0A000000u) == 0x08000000u;
        if (ldst && (i & 0x3A400000u) == 0x28400000u && ((i >> 10) & 31) == reg) return false;   // ldp's second
        if ((i & 31) != reg) continue;
        if ((i & 0x9F000000u) == 0x90000000u) {                                                      // adrp
            if (slot) return false;
            s64 imm = static_cast<s64>((((i >> 5) & 0x7FFFF) << 2) | ((i >> 29) & 3));
            if (imm & (1 << 20)) imm -= (1 << 21);
            out = (a & ~0xFFFull) + static_cast<u64>(imm << 12);
            return true;
        }
        if ((i & 0xFFE0FFE0u) == 0xAA0003E0u) {                                                      // mov xd, xm
            return valueBefore(img, rel, a, (i >> 16) & 31, n - k, slot, depth + 1, out);
        }
        if ((i & 0xFFC00000u) == 0x91000000u && !slot) {                                             // add xd, xn, #imm
            u64 base;
            if (!valueBefore(img, rel, a, (i >> 5) & 31, n - k, false, depth + 1, base)) return false;
            out = base + ((i >> 10) & 0xFFF);
            return true;
        }
        if ((i & 0xFFC00000u) == 0xF9400000u && slot) {
            // A field read back after this function stored it ("str x8, [x19, #16] ... ldr x1, [x19, #16]": a
            // constructor setting this.key, then looking it up): the value stored.
            const u32 base_reg = (i >> 5) & 31, imm = (i >> 10) & 0xFFF;
            for (int j = k + 1; j <= n && base_reg != 31; ++j) {
                const u64 b = at - 4ull * j;
                if (b < img.text_off) break;
                const u32 w = img.rd32(b);
                if ((w & 0xFFC00000u) == 0xF9000000u && ((w >> 5) & 31) == base_reg && ((w >> 10) & 0xFFF) == imm) {
                    return valueBefore(img, rel, b, w & 31, n - j, true, depth + 1, out);
                }
                if ((w & 0xFE1F0000u) == 0xD61F0000u || (w & 0xFC000000u) == 0x14000000u) break;
                if ((w & 0xFC000000u) == 0x94000000u && (base_reg < 19 || base_reg > 28)) break;
                const bool st = (w & 0x0A000000u) == 0x08000000u && !(w & 0x00400000u);
                if (!st && (w & 31) == base_reg) break;   // the base changed
            }
        }
        if ((i & 0xFFC00000u) == 0xF9400000u) {                                                      // ldr xd, [xn, #imm]
            u64 base;
            if (!valueBefore(img, rel, a, (i >> 5) & 31, n - k, false, depth + 1, base)) return false;
            const u64 g = base + ((i >> 10) & 0xFFF) * 8;
            const u64 p = rel.at(g);
            if (slot) {
                if (p) return false;
                out = g;
                return true;
            }
            if (!p) return false;
            out = p;
            return true;
        }
        if (ldst && !(i & 0x00400000u)) continue;                                                     // a store
        if ((i & 0x7E000000u) == 0x34000000u || (i & 0x7E000000u) == 0x36000000u) continue;          // cbz / tbz
        return false;                                                                                 // written otherwise
    }
    return false;
}

// Literals a call passes as an id: no spaces or control characters, 2 to 80 bytes.
bool idShapedLiteral(const std::string& s) {
    if (s.size() < 2 || s.size() > 80) return false;
    for (unsigned char c : s) {
        if (c <= 0x20 || c == 0x7F) return false;
    }
    return true;
}

// The C# string literals the game's code passes in x`reg` to `target` (calls and tail calls). il2cpp loads a
// literal from its own slot, filled on first use: "adrp; ldr x8, [GOT]; ldr x1, [x8]". Which literal a slot holds:
// v23 - v24 from the metadata's usage pairs and the binary's metadataUsages table (Il2CppMetadataRegistration's
// last {count, pointer}); from v27 the slot's initial value encodes it ((type << 29 | index << 1) | 1, type 5).
std::vector<std::string> literalArgs(const Image& img, const Relocs& rel, const il2cpp::Metadata& md,
                                     const std::vector<std::pair<u64, u32>>& targets, std::vector<std::string>& log,
                                     size_t* calls_out = nullptr, size_t* resolved_out = nullptr) {
    std::vector<std::string> out;
    if (md.literalCount() == 0 || targets.empty()) return out;
    std::map<u64, u32> slot_lit;
    if (md.version() < 27) {
        // Il2CppMetadataRegistration ends with {fieldOffsetsCount, fieldOffsets, typeDefinitionsSizesCount,
        // typeDefinitionsSizes, metadataUsagesCount, metadataUsages}: both first counts are the type count. The
        // table has a slot per destination index of the pairs (its count field isn't that: SUPERHOT's is the
        // number of usage lists), as Il2CppDumper reads it.
        const auto pairs = md.usagePairs();
        const u64 types = md.typeCount();
        u64 n = 0;
        for (const auto& p : pairs) n = std::max<u64>(n, static_cast<u64>(p.first) + 1);
        const u64 at = metadataRegistration(img, rel, types);   // &typeDefinitionsSizes
        u64 table = at ? rel.at(at + 16) : 0;
        if (n == 0 || n > 10000000 || table < img.data_off || table + n * 8 > img.mem.size()) table = 0;
        if (!table) {
            log.push_back("literals: no metadataUsages table in main");
            return out;
        }
        for (const auto& p : pairs) {
            if ((p.second >> 29) != 5) continue;
            if (p.first >= n) continue;
            const u64 s = rel.at(table + 8ull * p.first);
            if (s) slot_lit[s] = p.second & 0x1FFFFFFFu;
        }
        log.push_back("literals: " + std::to_string(slot_lit.size()) + " string literal slots (metadataUsages: " +
                      std::to_string(n) + " at " + hexOf(table) + ")");
    }
    auto literalAt = [&](u64 slot, u32& idx) {
        if (md.version() < 27) {
            const auto it = slot_lit.find(slot);
            if (it == slot_lit.end()) return false;
            idx = it->second;
        } else {
            const u64 v = img.rd64(slot);
            if ((v >> 32) != 0 || !(v & 1) || ((v >> 29) & 7) != 5) return false;
            idx = static_cast<u32>((v & 0x1FFFFFFEu) >> 1);
        }
        return idx < md.literalCount();
    };
    std::map<u64, u32> reg_of(targets.begin(), targets.end());
    std::set<std::string> seen;
    size_t calls = 0, resolved = 0;
    const u64 end = img.text_off + img.text_size;
    for (u64 a = img.text_off; a + 4 <= end; a += 4) {
        const u32 i = img.rd32(a);
        if ((i & 0x7C000000u) != 0x14000000u) continue;   // b / bl
        const u64 t = static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4);
        const auto it = reg_of.find(t);
        if (it == reg_of.end()) continue;
        ++calls;
        u64 slot;
        u32 idx;
        if (!valueBefore(img, rel, a, it->second, 24, true, 0, slot) || !literalAt(slot, idx)) continue;
        ++resolved;
        const std::string s = md.literal(idx);
        if (idShapedLiteral(s) && seen.insert(s).second) out.push_back(s);
    }
    if (calls_out) *calls_out = calls;
    if (resolved_out) *resolved_out = resolved;
    log.push_back("literals passed to the hooked method(s): " + std::to_string(resolved) + " of " + std::to_string(calls) +
                  " calls, " + std::to_string(out.size()) + " different");
    return out;
}

}   // namespace

std::vector<u32> resyncCave(u64 cave, u64 state, u64 resync, const std::vector<u32>& moves, u32 displaced, u64 back) {
    return resyncCaveCode(cave, state, resync, moves, displaced, back);
}

// Room for hook code in a Unity debug method nothing calls (defined with the recording code): the largest region.
static bool spareRoom(const Image& img, const std::vector<u8>& metadata, u64 need, u64& lo, u64& hi, u64& dead,
                      std::vector<std::string>& log);

// Emptied achievement classes: on Switch a port often swaps its achievement class for a "No" / "Null" / "Dummy" one
// whose overrides are all a bare ret (Ultimate Chicken Horse: NoAchievementChecker : AchievementChecker). The base
// class still has the real checks: each empty override becomes a branch to the base's method of the same name, and
// what they end in (the hooked sink, SetAchievement) does the rest. Only for a class that derives from the base
// (its parent in the metadata), with at least 3 empty methods that have a real base version and few with code.
static void addReenable(const Image& img, const il2cpp::Metadata& md, Result& r) {
    std::set<u64> hooked;
    for (const auto& h : r.hooks) hooked.insert(h.address);
    std::map<s32, size_t> type_of;   // type table index -> type definition
    for (size_t t = 0; t < md.typeCount(); ++t) type_of.emplace(md.type(t).byval_type, t);
    for (size_t t = 0; t < md.typeCount(); ++t) {
        const il2cpp::TypeDef n = md.type(t);
        const std::string ln = lower(n.name);
        if (!contains(ln, "achiev") && !contains(ln, "troph")) continue;
        const auto up = type_of.find(n.parent_type);
        if (up == type_of.end()) continue;
        for (size_t bt : {up->second}) {
            const il2cpp::TypeDef b = md.type(bt);
            std::vector<std::pair<u64, u64>> moves;   // empty override -> base code
            std::vector<std::string> names;
            size_t empty = 0, real = 0;
            for (u32 k = 0; k < n.method_count; ++k) {
                const il2cpp::MethodDef m = md.method(static_cast<size_t>(n.method_start) + k);
                if (m.name.empty() || m.name[0] == '.' || m.name[0] == '<' || (m.flags & 0x10)) continue;
                std::string why;
                const u64 at = unityCodeOf(img, md, m, why);
                if (!at) continue;
                if (img.rd32(at) != 0xD65F03C0u) {   // not empty: the class isn't only a stub
                    real += 1;
                    continue;
                }
                ++empty;
                if (hooked.count(at)) continue;      // the sink: hooked
                for (u32 j = 0; j < b.method_count; ++j) {
                    const il2cpp::MethodDef bm = md.method(static_cast<size_t>(b.method_start) + j);
                    if (bm.name != m.name || bm.param_count != m.param_count || (bm.flags & 0x400)) continue;
                    const u64 to = unityCodeOf(img, md, bm, why);
                    if (!to || img.rd32(to) == 0xD65F03C0u) continue;
                    moves.push_back({at, to});
                    names.push_back(m.name);
                    break;
                }
            }
            // A bare ret is often one body the linker shares between many empty functions: only an entry that one
            // method table slot points to and no bl reaches is this method's alone.
            if (!moves.empty()) {
                std::map<u64, u32> refs;
                for (const auto& mv : moves) refs[mv.first] = 0;
                for (const auto& x : img.relative) {
                    const auto it = refs.find(x.second);
                    if (it != refs.end()) ++it->second;
                }
                for (u64 a = img.text_off; a + 4 <= img.text_off + img.text_size; a += 4) {
                    const u32 i = img.rd32(a);
                    if ((i & 0xFC000000u) != 0x94000000u && (i & 0xFC000000u) != 0x14000000u) continue;
                    const auto it = refs.find(static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4));
                    if (it != refs.end()) it->second += 2;
                }
                size_t kept = 0;
                for (size_t k = 0; k < moves.size(); ++k) {
                    if (refs[moves[k].first] > 1) continue;   // shared
                    moves[kept] = moves[k];
                    names[kept++] = names[k];
                }
                if (kept < moves.size()) {
                    r.log.push_back("re-enable: " + n.full() + ": " + std::to_string(moves.size() - kept) +
                                    " empty method(s) share their code with others, left alone");
                }
                moves.resize(kept);
                names.resize(kept);
            }
            if (moves.size() < 3 || real > empty / 4) {
                if (!moves.empty()) {
                    r.log.push_back("re-enable: " + n.full() + " left alone (" + std::to_string(moves.size()) + " empty override(s), " +
                                    std::to_string(real) + " with code)");
                }
                continue;
            }
            std::string list;
            for (size_t k = 0; k < moves.size(); ++k) {
                std::vector<u8> branch;
                put32(branch, branchTo(moves[k].first, moves[k].second, 0x14000000u));
                ipsRecord(r.ips, moves[k].first, branch);
                if (k < 6) list += (k ? ", " : "") + names[k];
            }
            r.reenabled += (r.reenabled.empty() ? "" : "; ") + n.full() + " -> " + b.full() + " (" + std::to_string(moves.size()) + " methods)";
            r.log.push_back("re-enable: " + n.full() + " is an emptied " + b.full() + ": its " + std::to_string(moves.size()) +
                            " empty methods run the base's code again (" + list + (moves.size() > 6 ? ", ..." : "") + ")");
            break;
        }
    }
}

// After the unlock hooks: the resync methods nothing calls that reach one of them, each called from a method of
// the object it needs. Adds its cave and branch to r.ips (before EEOF) and moves `next` past it.
bool resyncName(const std::string& name) {
    static const char* const kVerbs[] = {"sync", "restore", "reapply", "resend", "retry", "refresh", "reconcile", "catchup", "missed", "verify"};
    static const char* const kNot[] = {"debug", "cheat", "test", "reset", "clear", "delete", "remove", "wipe"};
    const std::string l = lower(name);
    if (!contains(l, "achiev") && !contains(l, "troph")) return false;
    bool verb = false, bad = false;
    for (const char* w : kVerbs) verb |= contains(l, w);
    for (const char* w : kNot) bad |= contains(l, w);
    return verb && !bad;
}

static void addResync(const Image& img, const il2cpp::Metadata& md, Result& r, u64& next, u64 cave_end, u64 ram_end, u32 nbits) {
    std::vector<size_t> named;
    for (size_t i = 0; i < md.methodCount(); ++i) {
        const il2cpp::MethodDef m = md.method(i);
        if (m.declaring_type < 0 || m.param_count > 1 || (m.flags & 0x400)) continue;
        if (resyncName(m.name)) named.push_back(i);
    }
    if (named.empty()) return;
    std::set<u64> hooked;
    for (const auto& h : r.hooks) hooked.insert(h.address);
    std::map<u64, u32> callers;   // bl sites per target, all of .text
    for (u64 a = img.text_off; a + 4 <= img.text_off + img.text_size; a += 4) {
        const u32 i = img.rd32(a);
        if ((i & 0xFC000000u) == 0x94000000u) ++callers[static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4)];
    }
    // After the bits, and after the direct report's status words when there are some (before 0.16.7 both could
    // start at the same 16-byte boundary: a failed connect's result then read as "resync running", for good).
    const u64 state = r.report_status ? r.report_status + 16 : (r.bits + (nbits + 7) / 8 + 7) & ~7ull;
    for (size_t idx : named) {
        const il2cpp::MethodDef m = md.method(idx);
        const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
        std::string what = owner.full() + "." + m.name + "(";
        il2cpp::ParamDef p;
        if (m.param_count) {
            p = md.param(static_cast<size_t>(m.param_start));
            what += p.name;
        }
        what += ")";
        std::string reason;
        const u64 code = unityCodeOf(img, md, m, reason);
        if (!code) {
            r.log.push_back("resync: left out " + what + ": " + reason);
            continue;
        }
        if (callers.count(code)) {
            r.log.push_back("resync: " + what + " is called by the game (" + std::to_string(callers[code]) + " site(s)): it runs already");
            continue;
        }
        // It must reach an unlock hook, in its body or one call down.
        bool reaches = false;
        for (u64 t : callsFrom(img, code, 4096)) {
            if (hooked.count(t)) reaches = true;
            for (u64 u : reaches ? std::set<u64>() : callsFrom(img, t, 1024)) reaches |= hooked.count(u) > 0;
            if (reaches) break;
        }
        if (!reaches) {
            r.log.push_back("resync: left out " + what + ": doesn't reach an unlock hook");
            continue;
        }
        const bool is_static = m.flags & 0x10;
        const bool uses_this = !is_static && readsX0(img, code);
        // The trigger's type: the parameter's (its x0 is the argument), else the method's own (its x0 is `this`).
        s32 trigger_type = -1;
        if (m.param_count) {
            if (uses_this) {
                r.log.push_back("resync: left out " + what + ": needs both its object and its argument");
                continue;
            }
            for (size_t t = 0; t < md.typeCount() && trigger_type < 0; ++t) {
                if (md.type(t).byval_type == p.type) trigger_type = static_cast<s32>(t);
            }
            if (trigger_type < 0) {
                r.log.push_back("resync: left out " + what + ": its parameter isn't a class of the game");
                continue;
            }
        } else {
            trigger_type = m.declaring_type;
        }
        const il2cpp::TypeDef tt = md.type(static_cast<size_t>(trigger_type));
        u64 trigger = 0;
        u32 best_calls = 0;
        std::string trigger_name;
        for (u32 k = 0; k < tt.method_count; ++k) {
            const il2cpp::MethodDef c = md.method(static_cast<size_t>(tt.method_start) + k);
            if ((c.flags & 0x10) || (c.flags & 0x400) || c.name.empty() || c.name[0] == '.' || c.name[0] == '<' ||
                c.name == "Finalize") {
                continue;
            }
            std::string why2;
            const u64 at = unityCodeOf(img, md, c, why2);
            if (!at || at == code || hooked.count(at) || !movable(img.rd32(at))) continue;
            const auto it = callers.find(at);
            const u32 n = it == callers.end() ? 0 : it->second;
            if (n >= 2 && n > best_calls) {
                best_calls = n;
                trigger = at;
                trigger_name = tt.full() + "." + c.name;
            }
        }
        if (!trigger) {
            r.log.push_back("resync: left out " + what + ": no method of " + tt.full() + " runs often enough to call it from");
            continue;
        }
        if (state + 16 > ram_end) {
            r.log.push_back("resync: left out " + what + ": no room after the bits for its run counter");
            return;
        }
        // Arguments: static (arg, MethodInfo); instance (this, arg, MethodInfo).
        std::vector<u32> moves;
        if (m.param_count && is_static) {
            moves = {0xAA1F03E1u};                              // x0 = the object; x1 = 0
        } else if (m.param_count) {
            moves = {0xAA0003E1u, 0xAA1F03E0u, 0xAA1F03E2u};    // x1 = the object; x0 = 0 (unused); x2 = 0
        } else if (is_static) {
            moves = {0xAA1F03E0u};                              // x0 = 0
        } else {
            moves = {0xAA1F03E1u};                              // x0 = this; x1 = 0
        }
        const u64 cave = next;
        const std::vector<u32> cc = resyncCaveCode(cave, state, code, moves, img.rd32(trigger), trigger + 4);
        if (cave + cc.size() * 4 > cave_end) {
            r.log.push_back("resync: left out " + what + ": no room after .text");
            return;
        }
        std::vector<u8> bytes, branch;
        for (u32 w : cc) put32(bytes, w);
        ipsRecord(r.ips, cave, bytes);
        put32(branch, 0x14000000u | (static_cast<u32>((static_cast<s64>(cave) - static_cast<s64>(trigger)) / 4) & 0x3FFFFFFu));
        ipsRecord(r.ips, trigger, branch);
        next = (cave + cc.size() * 4 + 15) & ~15ull;
        r.resync = what + " at " + hexOf(code) + ", from " + trigger_name + " at " + hexOf(trigger);
        r.resync_state = state;
        r.log.push_back("resync: " + what + " at " + hexOf(code) + ": nothing calls it on Switch and it reaches an unlock hook; "
                        "called from " + trigger_name + " at " + hexOf(trigger) + " (" + std::to_string(best_calls) +
                        " callers) on its 16th, 256th, 4096th... run; run counter at main+" + hexOf(state));
        return;   // one is enough
    }
}

// Unreal C++ games whose achievement enum no UFUNCTION takes (GTA Trilogy: the game's code queues the value, a
// per-frame function unlocks it): the code that turns the value into its name looks the UEnum up by name
// (FindObject<UEnum>(ANY_PACKAGE, TEXT("Achievements"))) and checks the value against the enum's last one
// (cmp w19, #134; b.gt). The hook goes on the in-range path, inside that function, by number (register wV).
// Functions are taken as the code between two prologues (stp ..., [sp, #-N]!) around the name's use.
static std::vector<Target> ueRangeSites(const Image& img, const std::string& enum_name, s64 max_value,
                                        std::vector<std::string>& log) {
    std::vector<Target> out;
    if (max_value < 1 || max_value >= static_cast<s64>(kMaxValue)) return out;
    const u64 text_end = img.text_off + img.text_size;
    // The name as a whole UTF-16 literal.
    std::vector<u8> key(2, 0);
    for (char ch : enum_name) {
        key.push_back(static_cast<u8>(ch));
        key.push_back(0);
    }
    key.push_back(0);
    key.push_back(0);
    std::set<u64> names;
    const u8* begin = img.mem.data() + img.ro_off;
    const u8* end = begin + img.ro_size;
    for (const u8* p = begin; (p = std::search(p, end, key.begin(), key.end())) != end; ++p) {
        const u64 at = static_cast<u64>(p - img.mem.data()) + 2;
        if (!(at & 1)) names.insert(at);
    }
    if (names.empty()) return out;
    // adrp + add to one of them.
    std::vector<u64> refs;
    for (u64 a = img.text_off; a + 4 <= text_end; a += 4) {
        const u32 w = img.rd32(a);
        if ((w & 0x9F000000u) != 0x90000000u) continue;
        s64 imm = static_cast<s64>((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3));
        if (imm & (1 << 20)) imm -= (1 << 21);
        const u64 page = (a & ~0xFFFull) + static_cast<u64>(imm << 12);
        const u32 rd = w & 31;
        for (int j = 1; j < 8; ++j) {
            const u32 x = img.rd32(a + 4ull * j);
            if ((x & 0xFFC00000u) == 0x91000000u && ((x >> 5) & 31) == rd) {
                if (names.count(page + ((x >> 10) & 0xFFF))) refs.push_back(a);
                break;
            }
        }
    }
    auto prologue = [&](u64 a) {   // stp xA, xB, [sp, #-N]!
        const u32 w = img.rd32(a);
        return (w & 0xFFC003E0u) == 0xA98003E0u && ((w >> 21) & 1);
    };
    std::set<u64> seen;
    for (u64 ref : refs) {
        u64 lo = ref;
        while (lo > img.text_off && ref - lo < 0x8000 && !prologue(lo)) lo -= 4;
        u64 hi = ref + 4;
        while (hi < text_end && hi - ref < 0x8000 && !prologue(hi)) hi += 4;
        for (u64 a = lo; a + 8 <= hi; a += 4) {
            const u32 w = img.rd32(a), b = img.rd32(a + 4);
            if ((w & 0x7FC0001Fu) != 0x7100001Fu || (b & 0xFF000010u) != 0x54000000u) continue;   // cmp wV/xV, #imm; b.cond
            const s64 imm = (w >> 10) & 0xFFF;
            const u32 v = (w >> 5) & 31, cond = b & 0xF;
            u64 site = 0;
            // Out of range taken (b.gt / b.hi #max, b.ge / b.hs #max+1): the next instruction is in range.
            if (((cond == 0xC || cond == 0x8) && imm == max_value) || ((cond == 0xA || cond == 0x2) && imm == max_value + 1)) site = a + 8;
            // In range taken (b.le / b.ls #max, b.lt / b.lo #max+1): its target is.
            if (((cond == 0xD || cond == 0x9) && imm == max_value) || ((cond == 0xB || cond == 0x3) && imm == max_value + 1))
                site = condTarget(b, a + 4);
            if (!site || site >= text_end || !seen.insert(site).second) continue;
            const u32 first = img.rd32(site);
            const std::string what = "range check of " + enum_name + " in w" + std::to_string(v) + " at " + hexOf(a) +
                                     " (function at " + hexOf(lo) + ", uses its name at " + hexOf(ref) + ")";
            if (pcRelative(first)) {
                log.push_back("  left out the " + what + ": its in-range path starts with a PC-relative instruction");
                continue;
            }
            if ((v >= 9 && v <= 13) || v == 31) {
                log.push_back("  left out the " + what + ": the value is in x9-x13, the hook's own registers");
                continue;
            }
            Target t;
            t.method = enum_name + " in-range path (" + hexOf(lo) + "+" + hexOf(site - lo) + ")";
            t.address = site;
            t.arg_register = v;
            t.first_instruction = first;
            t.mid = true;
            log.push_back("  candidate " + what + ": hooked at " + hexOf(site) + ", inside the function");
            out.push_back(t);
        }
    }
    if (out.empty()) {
        log.push_back("  no code checks a value against " + enum_name + "'s last one (" + std::to_string(max_value) + ") where it looks " +
                      enum_name + " up by name (" + std::to_string(refs.size()) + " uses of the name)");
    }
    return out;
}

// The registers one instruction reads and the one it writes (-1 none), for the common data-processing, load / store,
// move and compare-and-branch forms; others read and write nothing as far as this knows. stop: a branch, call or return.
static void regAccess(u32 i, std::vector<unsigned>& reads, int& write, bool& stop) {
    const unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31, rt2 = (i >> 10) & 31;
    reads.clear();
    write = -1;
    stop = false;
    if ((i & 0x7C000000u) == 0x14000000u || (i & 0xFFFFFC1Fu) == 0xD65F0000u || (i & 0xFE000000u) == 0xD6000000u) {
        stop = true;   // b / bl / ret / br / blr
    } else if ((i & 0x1F000000u) == 0x0A000000u || (i & 0x1F000000u) == 0x0B000000u) {   // logical / add-sub, register
        reads = {rn, rm};   // mov wD, wM is orr wD, wzr, wM: register 31 is never counted
        write = static_cast<int>(rd);
    } else if ((i & 0x1F000000u) == 0x11000000u || (i & 0x1F800000u) == 0x12000000u || (i & 0x1F800000u) == 0x13000000u) {
        reads = {rn};   // add / sub immediate, logical immediate, bitfield (sxtw, lsl)
        write = static_cast<int>(rd);
    } else if ((i & 0x1F800000u) == 0x12800000u) {   // movn / movz / movk
        if (((i >> 29) & 3) == 3) reads = {rd};
        write = static_cast<int>(rd);
    } else if ((i & 0x1F000000u) == 0x10000000u) {   // adr / adrp
        write = static_cast<int>(rd);
    } else if ((i & 0x1F000000u) == 0x1B000000u) {   // madd / msub ...
        reads = {rn, rm, rt2};
        write = static_cast<int>(rd);
    } else if ((i & 0x1FE00000u) == 0x1A800000u) {   // csel ...
        reads = {rn, rm};
        write = static_cast<int>(rd);
    } else if ((i & 0x7E000000u) == 0x34000000u || (i & 0x7E000000u) == 0x36000000u) {   // cbz / cbnz / tbz / tbnz
        reads = {rd};
    } else if ((i & 0x3A000000u) == 0x28000000u) {   // load / store pair (general registers only)
        reads = {rn};
        if ((i & (1u << 26)) == 0) {
            if (i & (1u << 22)) write = static_cast<int>(rd);   // (the second register: rarely the one asked about)
            else reads.insert(reads.end(), {rd, rt2});
        }
    } else if ((i & 0x3B000000u) == 0x39000000u || (i & 0x3B200000u) == 0x38000000u || (i & 0x3B200C00u) == 0x38200800u) {
        const bool vector = (i & (1u << 26)) != 0;
        const bool load = ((i >> 22) & 3) != 0;
        reads = {rn};
        if ((i & 0x3B200C00u) == 0x38200800u) reads.push_back(rm);
        if (!vector) {
            if (load) write = static_cast<int>(rd);
            else reads.push_back(rd);
        }
    }
}

// Which comes first in a function's straight-line start for register x<reg> / w<reg>: a read ('r'), a write ('w'),
// or neither (0) before the first call, return or unconditional branch (at most 32 instructions).
static char firstAccess(const Image& img, u64 addr, unsigned reg) {
    const u64 end = img.text_off + img.text_size;
    std::vector<unsigned> reads;
    int write;
    bool stop;
    for (int n = 0; n < 32 && addr + 4 <= end; ++n, addr += 4) {
        regAccess(img.rd32(addr), reads, write, stop);
        if (stop) return 0;
        for (unsigned x : reads) {
            if (x == reg && x != 31) return 'r';
        }
        if (write == static_cast<int>(reg)) return 'w';
    }
    return 0;
}

// Old il2cpp (Unity 2018 and earlier) compiles a static method with an unused first parameter (__this, always null):
// its arguments start one register later. Seen from the code: the expected register isn't read first and the next
// one is (Phoenix Wright Trilogy: TrophyCtrl.set_tropthy(int) reads w1, its callers zero x0).
static u32 staticArgRegister(const Image& img, u64 addr, u32 reg) {
    return firstAccess(img, addr, reg) != 'r' && firstAccess(img, addr, reg + 1) == 'r' ? reg + 1 : reg;
}

// Does the function at addr set a flag array's element at the index in w<reg> to 1 (array[id] = true): sxtw of the
// id (or a copy of it), added to the array, then a strb / str of a register holding 1 at the element data (+0x20 in a
// managed array)? How a game records an unlock in its own trophy table (Phoenix Wright Trilogy: TrophyCtrl.set_tropthy
// sets trophy_work[id], skips one already set). Scans to the first ret, at most 400 instructions.
static bool setsFlagByParam(const Image& img, u64 addr, u32 reg) {
    const u64 end = img.text_off + img.text_size;
    u32 id = 1u << reg, index = 0, element = 0, one = 0;
    for (int n = 0; n < 400 && addr + 4 <= end; ++n, addr += 4) {
        const u32 i = img.rd32(addr);
        const unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
        if (i == 0xD65F03C0u) break;
        if ((i & 0x7C000000u) == 0x14000000u && (i >> 31)) {   // a call: the scratch registers are lost
            const u32 keep = 0xFFF80000u;                         // x19 and up survive
            id &= keep, index &= keep, element &= keep, one &= keep;
            continue;
        }
        const u32 bit = rd < 31 ? 1u << rd : 0;
        auto clear = [&]() { id &= ~bit, index &= ~bit, element &= ~bit, one &= ~bit; };
        if ((i & 0x7FE0FFE0u) == 0x2A0003E0u) {   // mov wD, wM
            const bool from_id = (id >> rm) & 1;
            clear();
            if (from_id) id |= bit;
        } else if ((i & 0xFFFFFC00u) == 0x93407C00u) {   // sxtw xD, wN
            const bool from_id = (id >> rn) & 1;
            clear();
            if (from_id) index |= bit;
        } else if ((i & 0xFFE0FC00u) == 0x8B000000u) {   // add xD, xN, xM
            const bool ok = ((index >> rm) & 1) || ((index >> rn) & 1);
            clear();
            if (ok) element |= bit;
        } else if (i == (0x320003E0u | rd) || i == (0x52800020u | rd)) {   // orr wD, wzr, #1 / mov wD, #1
            clear();
            one |= bit;
        } else if ((i & 0xFFC00000u) == 0x39000000u && ((i >> 10) & 0xFFF) == 0x20) {   // strb wT, [xN, #0x20]
            if (((element >> rn) & 1) && ((one >> rd) & 1)) return true;
        } else if ((i & 0xFFC00000u) == 0xB9000000u && ((i >> 10) & 0xFFF) == 0x8) {   // str wT, [xN, #0x20]
            if (((element >> rn) & 1) && ((one >> rd) & 1)) return true;
        } else {
            std::vector<unsigned> reads;
            int write;
            bool stop;
            regAccess(i, reads, write, stop);
            if (write >= 0 && write < 31) {
                const u32 w = 1u << write;
                id &= ~w, index &= ~w, element &= ~w, one &= ~w;   // anything else writing the register
            }
        }
    }
    return false;
}

Result make(const std::string& main_nso, const std::vector<u8>& metadata, const std::vector<std::string>& string_ids, size_t list_ids) {
    Result r;
    r.engine = metadata.empty() ? "unreal" : "unity";
    Image img;
    if (!loadImage(main_nso, img, r.why)) return r;
    {
        int n = 32;
        while (n > 8 && img.build_id[n - 1] == 0) --n;
        char b[3];
        for (int i = 0; i < n; ++i) {
            std::snprintf(b, sizeof(b), "%02X", img.build_id[i]);
            r.build_id_full += b;
            if (i < 8) r.build_id += b;
        }
    }
    r.log.push_back("main: build " + r.build_id_full + ", " + std::to_string(img.relative.size()) +
                    " relocations, .text ends " + hexOf(img.text_off + img.text_size) + ", .bss ends " + hexOf(img.end));

    // Free space: code after .text (up to .rodata), the counter + bit array after .bss (up to the page end).
    u64 cave_start = (img.text_off + img.text_size + 15) & ~15ull;
    u64 cave_end = img.ro_off;
    u64 spare_entry = 0;   // a debug function giving its bytes to the hook code (its entry becomes a ret), 0 none
    const u64 ram_end = img.mapped;

    struct Candidate {
        Target t;
        int rank = 0;
    };
    // The platform layer first (the last call before the console's own service), then plain unlock verbs.
    auto rankOf = [](const std::string& name, const std::string& owner) {
        const std::string l = lower(name);
        const int platform = (contains(lower(owner), "platform") ? 4 : 0) - (otherPlatform(owner) ? 8 : 0);
        return platform + (contains(l, "unlock") || contains(l, "trigger") || contains(l, "award") || contains(l, "grant") ? 2 : 1) +
               (analyzer::achievementWord(l) ? 1 : 0);
    };
    std::vector<Candidate> best;
    std::vector<il2cpp::EnumMember> best_members;
    std::string best_enum;
    std::vector<std::string> ids;

    u64 name_blocks = 0;   // Unreal names: the name pool's blocks (the hooks read an FName)
    il2cpp::Metadata md;
    if (metadata.empty()) {
        // Unreal Engine: UFUNCTIONs that unlock and take an achievement enum, from the reflection data in main.
        std::vector<UeEnum> enums;
        std::vector<UeFunction> functions;
        unrealReflection(img, enums, functions);
        for (const UeEnum& e : ueAchievementEnums(enums, r.log)) {
            r.log.push_back("enum " + e.name + ": " + std::to_string(e.members.size()) + " achievements");
            if (e.members.size() > best_members.size()) {
                best_members = e.members;
                best_enum = e.name;
            }
        }
        if (best_enum.empty()) {
            // The engine's own Blueprint node WriteAchievementProgress(ctx, pc, FName name, float percent, tag): its
            // C++ function, from its exec thunk; the name is read from the name pool in the hook.
            for (const UeFunction& f : functions) {
                if (f.name != "WriteAchievementProgress") continue;
                const u64 addr = thunkFinalCall(img, f.thunk);
                if (!addr || addr < img.text_off || addr >= img.text_off + img.text_size) {
                    r.log.push_back("  left out WriteAchievementProgress: its thunk (" + hexOf(f.thunk) + ") ends with no call taking x2");
                    continue;
                }
                const u32 first = img.rd32(addr);
                if (!movable(first) || first == 0xD65F03C0u) {
                    r.log.push_back("  left out WriteAchievementProgress at " + hexOf(addr) + ": its first instruction can't be moved");
                    continue;
                }
                if (std::any_of(best.begin(), best.end(), [&](const Candidate& b) { return b.t.address == addr; })) continue;
                Candidate cand;
                cand.t.method = "UAchievementWriteCallbackProxy::WriteAchievementProgress(AchievementName)";
                cand.t.address = addr;
                cand.t.arg_register = 2;
                cand.t.first_instruction = first;
                cand.rank = 3;
                r.log.push_back("  candidate " + cand.t.method + " at " + hexOf(addr) + " (thunk " + hexOf(f.thunk) + ", x2)");
                best.push_back(cand);
            }
            if (!best.empty()) {
                name_blocks = ueNameBlocks(img, r.log);
                for (const auto& s : string_ids) {
                    if (!s.empty() && s.size() < 256 && std::find(ids.begin(), ids.end(), s) == ids.end()) ids.push_back(s);
                }
                if (!name_blocks) {
                    best.clear();
                    ids.clear();
                } else if (ids.empty()) {
                    r.log.push_back("WriteAchievementProgress unlocks by name, but no names are known: add its PC list (tools/fetch_steam.py)");
                    best.clear();
                    name_blocks = 0;
                } else {
                    r.log.push_back("string ids: " + std::to_string(ids.size()) + " known names (PC list and ids found in the game)");
                }
            }
        }
        if (best_enum.empty() && !name_blocks) {
            // Any engine: exported symbols, or the known ids passed as strings.
            Result n = makeNative(main_nso, string_ids);
            n.log.insert(n.log.begin(), functions.empty() && enums.empty()
                                            ? "no Unreal reflection data and no global-metadata.dat: looking for any engine's unlock"
                                            : "no achievement enum in the game's Unreal reflection data: looking for any engine's unlock");
            n.log.insert(n.log.begin(), r.log.begin(), r.log.end());
            return n;
        }
        if (!name_blocks) {
        // Each thunk's callee; then how often each callee is called or pointed to (ICF can merge empty functions).
        std::vector<std::pair<UeFunction, std::pair<u64, u32>>> calls;
        for (const UeFunction& f : functions) {
            std::string reason;
            if (!unlockingName(f.name, std::string(), reason)) {
                r.log.push_back("  left out " + f.name + ": " + reason);
                continue;
            }
            u32 reg = 0;
            const u64 target = thunkTarget(img, f.thunk, reg);
            if (!target || target < img.text_off || target >= img.text_off + img.text_size) {
                r.log.push_back("  left out " + f.name + ": its thunk (" + hexOf(f.thunk) + ") passes no byte to a function");
                continue;
            }
            calls.push_back({f, {target, reg}});
        }
        std::vector<std::pair<u64, u32>> refs;
        for (const auto& c : calls) refs.push_back({c.second.first, 0});
        std::sort(refs.begin(), refs.end());
        auto bump = [&](u64 t) {
            auto it = std::lower_bound(refs.begin(), refs.end(), std::make_pair(t, 0u));
            if (it != refs.end() && it->first == t) ++it->second;
        };
        for (u64 a = img.text_off; !refs.empty() && a < img.text_off + img.text_size; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0x7C000000u) == 0x14000000u) bump(a + branchOffset(w));
        }
        for (const auto& rel : img.relative) {
            if (rel.second >= img.text_off && rel.second < img.text_off + img.text_size) bump(rel.second);
        }
        const Relocs sorted(img);
        for (const auto& c : calls) {
            const u64 addr = c.second.first;
            const u32 n = std::lower_bound(refs.begin(), refs.end(), std::make_pair(addr, 0u))->second;
            const std::string what = c.first.name + "(" + best_enum + ")";   // renamed below with the parameter
            if (n > 2) {
                r.log.push_back("  left out " + what + ": its code at " + hexOf(addr) + " is reached from " +
                                std::to_string(n) + " places (shared)");
                continue;
            }
            // Its parameter must be of the achievement enum (UHT's parameter list says so).
            const std::string param = ueEnumParam(img, sorted, c.first.name, best_enum);
            if (param.empty()) {
                r.log.push_back("  left out " + c.first.name + ": no parameter of type " + best_enum);
                continue;
            }
            const u32 first = img.rd32(addr);
            if (!movable(first)) {
                r.log.push_back("  left out " + what + ": starts with a PC-relative instruction");
                continue;
            }
            Candidate cand;
            cand.t.method = c.first.name + "(" + param + ")";
            cand.t.address = addr;
            cand.t.arg_register = c.second.second;
            cand.t.first_instruction = first;
            cand.rank = rankOf(c.first.name, std::string());
            if (std::any_of(best.begin(), best.end(), [&](const Candidate& b) { return b.t.address == addr; })) continue;
            r.log.push_back("  candidate " + what + " at " + hexOf(addr) + " (thunk " + hexOf(c.first.thunk) + ", w" +
                            std::to_string(cand.t.arg_register) + ")" + (first == 0xD65F03C0u ? ", an empty stub on Switch" : ""));
            best.push_back(cand);
        }
        if (best.empty()) {
            // No UFUNCTION takes it: the game's own C++ code unlocks by number (a range check where it names it).
            s64 last = 0;
            for (const auto& m : best_members) last = std::max(last, m.value);
            for (const Target& t : ueRangeSites(img, best_enum, last, r.log)) {
                Candidate cand;
                cand.t = t;
                cand.rank = 2;
                best.push_back(cand);
            }
        }
        if (best.empty()) {
            r.why = "no Unreal function that unlocks passes an achievement enum (see the log)";
            return r;
        }
        }   // !name_blocks
    } else {
    if (!md.load(metadata, r.why)) return r;
    if (!md.tokensUsable() && !md.methodIndexUsable()) {
        r.why = "metadata v" + std::to_string(md.version()) + ": its methods couldn't be read";
        return r;
    }

    // Where a method's code is: v24.2+ per image (CodeGenModule, row = token), before one table for all.
    Module global;
    if (md.methodIndexUsable()) {
        s32 top = -1;
        for (size_t i = 0; i < md.methodCount(); ++i) top = std::max(top, md.method(i).method_index);
        if (!findGlobalTable(img, static_cast<u32>(top + 1), global)) {
            r.why = "metadata v" + std::to_string(md.version()) + ": the method pointer table (" +
                    std::to_string(top + 1) + " methods) wasn't found in main";
            return r;
        }
        r.log.push_back("method pointers: one table of " + std::to_string(global.count) + " at main+" + hexOf(global.pointers));
    }
    std::vector<std::pair<std::string, Module>> modules;
    // 0 = no code; out-of-range / shared code give a reason.
    auto codeOf = [&](const il2cpp::MethodDef& m, std::string& reason) -> u64 {
        Module mod;
        u64 slot;
        if (md.methodIndexUsable()) {
            if (m.method_index < 0 || static_cast<u32>(m.method_index) >= global.count) {
                reason = "no code on Switch";
                return 0;
            }
            mod = global;
            slot = static_cast<u32>(m.method_index);
        } else {
            const std::string image = md.imageOfType(m.declaring_type);
            auto it = std::find_if(modules.begin(), modules.end(), [&](const auto& p) { return p.first == image; });
            if (it != modules.end()) {
                mod = it->second;
            } else {
                findModule(img, image, mod);
                modules.emplace_back(image, mod);
            }
            const u32 row = m.token & 0xFFFFFF;
            if (mod.count == 0 || row == 0 || row > mod.count) {
                reason = "no method table for " + image;
                return 0;
            }
            slot = row - 1;
        }
        const u64 addr = img.rd64(mod.pointers + slot * 8);
        if (addr == 0 || addr < img.text_off || addr >= img.text_off + img.text_size) {
            reason = "no code on Switch";
            return 0;
        }
        size_t shared = 0;
        for (u32 k = 0; k < mod.count; ++k) shared += img.rd64(mod.pointers + k * 8ull) == addr;
        if (shared > 1) {
            reason = "its code is shared with other methods";
            return 0;
        }
        if (!movable(img.rd32(addr))) {
            char hx[16];
            std::snprintf(hx, sizeof(hx), "%08X", img.rd32(addr));
            reason = std::string("starts with a PC-relative instruction (") + hx + ")";
            return 0;
        }
        return addr;
    };

    // Goldberg-like: another platform's unlock (SteamAchievements.Unlock, PS4Trophies.Award...) is kept when the
    // game's own code calls it on Switch (a b / bl from a method of a class that isn't another platform's: the port
    // runs that backend over a Switch stub). Calls only from other platforms' code or an SDK's sample scripts (SIGNALIS:
    // the Xbox GDK wrapper, called by UnlockAchievementSampleLogic) are dead on Switch. Those kept rank after every other candidate.
    std::map<u64, std::vector<u64>> callers;   // target -> call sites
    std::vector<std::pair<u64, std::string>> owner_at;   // method code address -> its class, sorted
    bool callers_known = false;
    auto ensureCallers = [&]() {
        if (!callers_known) {
            callers_known = true;
            for (u64 a = img.text_off; a + 4 <= img.text_off + img.text_size; a += 4) {
                const u32 i = img.rd32(a);
                if ((i & 0x7C000000u) == 0x14000000u) {
                    callers[static_cast<u64>(static_cast<s64>(a) + signExtend(i & 0x3FFFFFFu, 26) * 4)].push_back(a);
                }
            }
            for (size_t k = 0; k < md.methodCount(); ++k) {
                const il2cpp::MethodDef x = md.method(k);
                if (x.declaring_type < 0) continue;
                std::string why;
                const u64 at = codeOf(x, why);
                if (at) owner_at.emplace_back(at, md.type(static_cast<size_t>(x.declaring_type)).full());
            }
            std::sort(owner_at.begin(), owner_at.end());
        }
    };
    // An empty method (just ret) that no code calls or jumps to, and not virtual: the compiler dropped the calls to it
    // (Phoenix Wright Trilogy's TrophyManager.UnlockTrophy, emptied on Switch): a hook there never runs. Virtual ones
    // stay (called through the vtable: Ultimate Chicken Horse's NoAchievementChecker).
    auto deadStub = [&](const il2cpp::MethodDef& m, u64 addr) {
        if (img.rd32(addr) != 0xD65F03C0u || (m.flags & 0x40)) return false;
        ensureCallers();
        return callers.find(addr) == callers.end();
    };
    // The register of parameter k (0-based): x(k+1) after `this`; static methods from x(k), or x(k+1) for old il2cpp.
    auto argOf = [&](const il2cpp::MethodDef& m, u64 addr, u32 k) -> u32 {
        return (m.flags & 0x10) ? staticArgRegister(img, addr, k) : k + 1;
    };
    auto unlocks = [&](const il2cpp::MethodDef& m, const std::string& owner, std::string& reason) {
        if (unlockingName(m.name, owner, reason)) return true;
        if (reason != "other platform's code") return false;
        ensureCallers();
        std::string why;
        const u64 addr = codeOf(m, why);
        const auto it = addr ? callers.find(addr) : callers.end();
        if (it == callers.end()) return false;
        for (u64 site : it->second) {
            auto o = std::upper_bound(owner_at.begin(), owner_at.end(), std::make_pair(site, std::string("\xff")));
            if (o == owner_at.begin()) continue;
            --o;
            const std::string lo = lower(o->second);
            if (otherPlatform(o->second) || contains(lo, "sample") || contains(lo, "example") || contains(lo, "demo") ||
                contains(lo, "test")) {
                continue;   // an SDK's sample scripts call it, not the game
            }
            r.log.push_back("  kept " + owner + "." + m.name + ": another platform's code, called by " + o->second);
            reason.clear();
            return true;
        }
        return false;
    };

    // Does this metadata belong to this main? Most property accessors are a load or store through x0 and a ret: at
    // the right slots far more of them are than one or two slots off. A base game's metadata with an update's main
    // (the update's RomFS couldn't be read) gives no such peak: the hooks would patch other functions.
    {
        auto slotCode = [&](const il2cpp::MethodDef& m, s64 d) -> u64 {
            Module mod;
            s64 slot;
            if (md.methodIndexUsable()) {
                if (m.method_index < 0) return 0;
                mod = global;
                slot = m.method_index + d;
            } else {
                const std::string image = md.imageOfType(m.declaring_type);
                auto it = std::find_if(modules.begin(), modules.end(), [&](const auto& p) { return p.first == image; });
                if (it != modules.end()) {
                    mod = it->second;
                } else {
                    findModule(img, image, mod);
                    modules.emplace_back(image, mod);
                }
                slot = static_cast<s64>(m.token & 0xFFFFFF) - 1 + d;
            }
            if (mod.count == 0 || slot < 0 || slot >= static_cast<s64>(mod.count)) return 0;
            return img.rd64(mod.pointers + static_cast<u64>(slot) * 8);
        };
        auto accessor = [&](u64 a) {
            if (a < img.text_off || a + 8 > img.text_off + img.text_size) return false;
            const u32 w = img.rd32(a);
            return img.rd32(a + 4) == 0xD65F03C0u && (w & 0x3B000000u) == 0x39000000u && ((w >> 5) & 31) == 0;
        };
        size_t at[5] = {}, sampled = 0;
        for (size_t i = 0; i < md.methodCount() && sampled < 4000; ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if (m.name.compare(0, 4, "get_") != 0 && m.name.compare(0, 4, "set_") != 0) continue;
            ++sampled;
            for (s64 d = -2; d <= 2; ++d) at[d + 2] += accessor(slotCode(m, d));
        }
        // Exact when the tables are known: one slot per method index (v24.0 / 24.1), per method of each image
        // (later). Otherwise the accessors' peak at their own slot.
        std::string mismatch;
        bool counted = false;
        if (md.methodIndexUsable()) {
            s32 top = -1;
            for (size_t i = 0; i < md.methodCount(); ++i) top = std::max(top, md.method(i).method_index);
            counted = true;
            if (static_cast<u64>(top) + 1 != global.count)
                mismatch = std::to_string(top + 1) + " method indexes in the metadata, " + std::to_string(global.count) + " in main";
        } else {
            std::map<std::string, size_t> per_image;
            for (size_t i = 0; i < md.methodCount(); ++i) ++per_image[md.imageOfType(md.method(i).declaring_type)];
            for (const auto& im : per_image) {
                Module mod;
                if (im.first.empty() || !findModule(img, im.first, mod) || mod.count == 0) continue;
                counted = true;
                if (mod.count != im.second && mismatch.empty())
                    mismatch = im.first + ": " + std::to_string(im.second) + " methods in the metadata, " +
                               std::to_string(mod.count) + " in main";
            }
        }
        const size_t off = std::max({at[0], at[1], at[3], at[4]});
        if (counted) {
            addCheck(r, "metadata", mismatch.empty(), mismatch.empty() ? "method counts match main" : "method count mismatch: " + mismatch);
        } else if (sampled >= 200) {
            addCheck(r, "metadata", !(at[2] * 10 < off * 11),
                     std::to_string(at[2]) + " of " + std::to_string(sampled) + " accessors at their slot, " + std::to_string(off) +
                         " off (no method table to count)");
        }
        r.log.push_back("metadata check: " + std::to_string(at[2]) + " of " + std::to_string(sampled) +
                        " property accessors are one load / store at their slot, " + std::to_string(off) + " at most one or two off" +
                        (counted ? mismatch.empty() ? "; method counts match" : "; " + mismatch : ""));
        if ((counted && !mismatch.empty()) || (!counted && sampled >= 200 && at[2] * 10 < off * 11)) {
            r.why = "global-metadata.dat doesn't match main (probably the base game's, with the update's main): start the "
                    "game, open TrophyScout from the album and press - to take it from the game's memory, then analyze again";
            return r;
        }
    }

    // 1. Methods taking an achievement enum.
    for (const il2cpp::Enum& e : md.enums()) {
        const std::string full = e.ns.empty() ? e.name : e.ns + "." + e.name;
        if (!analyzer::isAchievementEnumName(e.name) && !analyzer::isAchievementEnumName(e.ns)) continue;
        std::vector<il2cpp::EnumMember> members;
        for (const auto& m : e.members) {
            if (!analyzer::isSentinelMember(m.name) && m.value >= 0 && m.value <= kMaxValue) members.push_back(m);
        }
        if (members.size() < 2) continue;
        const s32 byval = md.type(static_cast<size_t>(e.type_index)).byval_type;
        r.log.push_back("enum " + full + ": " + std::to_string(members.size()) + " achievements");

        std::vector<Candidate> found;
        for (size_t i = 0; i < md.methodCount(); ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if (m.param_count < 1 || md.param(static_cast<size_t>(m.param_start)).type != byval) continue;
            const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
            Candidate c;
            c.t.method = owner.full() + "." + m.name + "(" + md.param(static_cast<size_t>(m.param_start)).name + ")";
            std::string reason;
            if (!unlocks(m, owner.full(), reason)) {
                r.log.push_back("  left out " + c.t.method + ": " + reason);
                continue;
            }
            if (m.flags & 0x400) {
                r.log.push_back("  left out " + c.t.method + ": abstract");
                continue;
            }
            const u64 addr = codeOf(m, reason);
            if (!addr) {
                r.log.push_back("  left out " + c.t.method + ": " + reason);
                continue;
            }
            if (deadStub(m, addr)) {
                r.log.push_back("  left out " + c.t.method + ": empty and never called (the calls to it were compiled away)");
                continue;
            }
            c.t.address = addr;
            c.t.arg_register = argOf(m, addr, 0);   // instance methods get `this` in x0
            c.t.first_instruction = img.rd32(addr);
            c.rank = rankOf(m.name, owner.full());
            r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr) +
                            ((m.flags & 0x10) && c.t.arg_register ? " (static, after an unused x0)" : ""));
            found.push_back(c);
        }
        if (found.size() > best.size() || (!found.empty() && found.size() == best.size() && members.size() > best_members.size())) {
            best = found;
            best_members = members;
            best_enum = full;
        }
    }

    // Names for by-name / by-object hooks. Besides the PC list's ids, the C# literals the game's code passes: to the
    // hooked methods (`hooked`) and to every method of an achievement class whose first parameter is a string named
    // like an id or a key (lookups like SUPERHOT's SystemAchievementManager.get_Item(key): only read, never hooked).
    // When the game passes names of its own and none is a PC id (SUPERHOT: "bullet_to_bullet", Steam
    // ACH_BULLET_SHOT), those are the names: the PC entries are matched to them afterwards, by words.
    auto takeNames = [&](std::vector<std::pair<u64, u32>> targets) {
        s32 str_type = -1;
        for (size_t t = 0; t < md.typeCount() && str_type < 0; ++t) {
            const il2cpp::TypeDef td = md.type(t);
            if (td.name == "String" && td.ns == "System") str_type = td.byval_type;
        }
        for (size_t i = 0; i < md.methodCount() && str_type >= 0; ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if (m.param_count < 1 || m.param_count > 2 || (m.flags & 0x400) || m.declaring_type < 0) continue;
            const il2cpp::ParamDef p = md.param(static_cast<size_t>(m.param_start));
            const std::string pl = lower(p.name);
            if (p.type != str_type || !(idLikeParam(p.name) || pl == "key" || endsWith(pl, "key") || pl == "name")) continue;
            const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
            if (!analyzer::achievementWord(lower(owner.full() + "." + m.name))) continue;
            std::string why;
            const u64 addr = codeOf(m, why);
            if (addr) targets.emplace_back(addr, (m.flags & 0x10) ? 0 : 1);
        }
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end(), [](const auto& a, const auto& b) { return a.first == b.first; }),
                      targets.end());
        size_t calls = 0, resolved = 0;
        std::vector<std::string> passed = literalArgs(img, Relocs(img), md, targets, r.log, &calls, &resolved);
        // A name set, not a few stray literals (SIGNALIS: "bad", "die", "gun" in 4 of 20 calls): 4 names or more,
        // from at least half the calls.
        if (passed.size() < 4 || resolved * 2 < calls) {
            if (!passed.empty()) r.log.push_back("  too few to be the game's names: not used");
            passed.clear();
        }
        // The PC ids anywhere in the game's literals (SIGNALIS passes 3 literals itself, its 13 Steam ids otherwise):
        // then they are the game's names, and the literals passed only add to them.
        bool pc_in_game = false, any_pc = false;
        {
            std::set<std::string> want;
            for (const auto& x : string_ids) {
                if (!x.empty()) want.insert(x);
            }
            any_pc = !want.empty();
            for (size_t k = 0; k < md.literalCount() && !want.empty() && !pc_in_game; ++k) {
                pc_in_game = want.count(md.literal(static_cast<u32>(k))) != 0;
            }
        }
        if (passed.size() >= 2 && !pc_in_game) {
            ids = passed;
            std::string some;
            for (size_t k = 0; k < passed.size() && k < 4; ++k) some += (k ? ", " : "") + passed[k];
            r.log.push_back("the game passes its own names (" + some + (passed.size() > 4 ? ", ..." : "") + ")" +
                            (any_pc ? ", not the PC list's ids: hooked by those" : ""));
            return;
        }
        for (const auto& x : string_ids) {
            if (!x.empty() && x.size() < 256 && std::find(ids.begin(), ids.end(), x) == ids.end()) ids.push_back(x);
        }
        if (ids.empty()) ids = passed;
    };

    // 1b. Methods taking an achievement object whose id is a string field (TKoU's UnlockAchievement(AchievementData),
    //     DAVE THE DIVER), or such an object's own Unlock(): the field from its getter (get_Id: ldr x0, [x0, #off]).
    //     Taken over an enum whose methods don't say unlock / award / grant (DAVE's event-trigger enum).
    std::vector<Candidate> by_object;
    {
        std::map<s32, size_t> type_of;
        s32 bool_type = -2;
        for (size_t t = 0; t < md.typeCount(); ++t) {
            const il2cpp::TypeDef td = md.type(t);
            type_of.emplace(td.byval_type, t);
            if (td.name == "Boolean" && td.ns == "System") bool_type = td.byval_type;
        }
        std::map<size_t, s32> field_of;   // type -> id field offset (-1: none)
        const Relocs rel_obj(img);
        u64 md_reg = 0;         // Il2CppMetadataRegistration, looked up on first need
        bool md_reg_known = false;
        auto idField = [&](size_t t) -> s32 {
            const auto it = field_of.find(t);
            if (it != field_of.end()) return it->second;
            static const char* const kIdNames[] = {"get_Id", "get_ID", "get_ApiName", "get_ApiId", "get_AchievementId",
                                                   "get_AchievementID", "get_SteamId", "get_SteamID", "get_Key",
                                                   "get_PlatformId", "get_Identifier", "get_InternalName"};
            const size_t kNamed = sizeof(kIdNames) / sizeof(kIdNames[0]);
            s32 best_off = -1;
            size_t best_rank = 99;
            // The type, then its base classes (Nine Sols: AchievementData : GameFlagDescriptable : GameFlagBase).
            std::vector<size_t> chain{t};
            for (int g = 0; g < 6; ++g) {
                const auto up = type_of.find(md.type(chain.back()).parent_type);
                if (up == type_of.end() || md.type(up->second).ns == "UnityEngine" || md.type(up->second).ns == "System") break;
                chain.push_back(up->second);
            }
            for (size_t tt : chain) {
            const il2cpp::TypeDef td = md.type(tt);
            for (u32 k = 0; k < td.method_count; ++k) {
                const il2cpp::MethodDef g = md.method(static_cast<size_t>(td.method_start) + k);
                if (g.param_count || (g.flags & 0x10)) continue;
                for (size_t n = 0; n <= kNamed; ++n) {
                    const bool named = n < kNamed && g.name == kIdNames[n];
                    const bool ends_id = n == kNamed && g.name.rfind("get_", 0) == 0 && g.name.size() > 6 &&
                                         (endsWith(g.name, "Id") || endsWith(g.name, "ID"));   // get_GetSaveID: last
                    if (!(named || ends_id) || n >= best_rank) continue;
                    std::string why;
                    const u64 at = codeOf(g, why);
                    if (!at) continue;
                    const u32 ld = img.rd32(at);
                    if ((ld & 0xFFC003FFu) != 0xF9400000u || img.rd32(at + 4) != 0xD65F03C0u) continue;   // ldr x0, [x0, #off]; ret
                    best_off = static_cast<s32>(((ld >> 10) & 0xFFF) * 8);
                    best_rank = n;
                }
            }
            }
            // No getter: a plain string field with such a name (SUPERHOT's SystemAchievement.Key, the platform
            // object every unlock reaches), its offset from the binary's fieldOffsets.
            if (best_off < 0) {
                if (!md_reg_known) {
                    md_reg_known = true;
                    md_reg = metadataRegistration(img, rel_obj, md.typeCount());
                }
                static const char* const kFieldNames[] = {"id", "key", "apiname", "apiid", "achievementid", "steamid",
                                                          "platformid", "identifier", "internalname", "achievementkey"};
                // Then another platform's id for it (SteamId, XboxAch_ID, GogAchievementName...): the same names
                // on every store, so a PC or console list matches them.
                auto platformId = [](std::string l) {
                    l.erase(std::remove(l.begin(), l.end(), '_'), l.end());
                    static const char* const kStores[] = {"steam", "xbox", "xbl", "gdk", "psn", "ps4", "ps5", "ps", "gog",
                                                          "galaxy", "epic", "eos", "stadia"};
                    for (const char* st : kStores) {
                        if (l.rfind(st, 0) != 0) continue;
                        std::string rest = l.substr(std::string(st).size());
                        for (const char* mid : {"achievement", "trophy", "ach", "api", ""}) {
                            if (rest.rfind(mid, 0) == 0) {
                                const std::string end = rest.substr(std::string(mid).size());
                                if (end == "id" || end == "name" || end == "key") return true;
                            }
                        }
                    }
                    return false;
                };
                for (int pass = 0; pass < 2 && best_off < 0; ++pass)
                for (size_t tt : chain) {
                    const il2cpp::TypeDef td = md.type(tt);
                    for (u16 k = 0; k < td.field_count && td.field_start >= 0 && best_off < 0; ++k) {
                        const il2cpp::FieldDef f = md.field(static_cast<size_t>(td.field_start) + k);
                        std::string l = lower(f.name);
                        if (l.size() > 1 && (l[0] == '_' || l.rfind("m_", 0) == 0)) l = l.substr(l[0] == '_' ? 1 : 2);
                        const bool named = std::find_if(std::begin(kFieldNames), std::end(kFieldNames),
                                                        [&](const char* x) { return l == x; }) != std::end(kFieldNames);
                        if (pass == 0 ? !named : !platformId(l)) continue;
                        u8 kind = 0;
                        u16 attrs = 0;
                        if (!binaryType(img, rel_obj, md_reg, f.type, kind, attrs) || kind != 0x0E || (attrs & 0x10)) continue;
                        best_off = fieldOffset(img, rel_obj, md_reg, tt, k);
                    }
                    if (best_off >= 0) break;
                }
            }
            field_of[t] = best_off;
            return best_off;
        };
        for (size_t i = 0; i < md.methodCount(); ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if (m.declaring_type < 0 || (m.flags & 0x400)) continue;
            const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
            std::string reason;
            const bool acquired = contains(lower(m.name), "acquire");   // OnAcquired(bool): a flag-change handler
            if (!analyzer::achievementWord(lower(owner.full() + "." + m.name)) ||
                (!unlocks(m, owner.full(), reason) && !acquired)) {
                continue;
            }
            s32 field = -1, require = -1;
            u32 reg = 0;
            std::string obj;
            const il2cpp::ParamDef p0 = m.param_count ? md.param(static_cast<size_t>(m.param_start)) : il2cpp::ParamDef();
            const auto p0t = m.param_count ? type_of.find(p0.type) : type_of.end();
            if (p0t != type_of.end() && analyzer::achievementWord(lower(md.type(p0t->second).name))) {
                field = idField(p0t->second);
                reg = (m.flags & 0x10) ? 0 : 1;
                obj = p0.name;
            } else if (!(m.flags & 0x10) && analyzer::achievementWord(lower(owner.name)) &&
                       (m.param_count == 0 || (m.param_count == 1 && p0.type == bool_type))) {
                field = idField(static_cast<size_t>(m.declaring_type));   // the object's own Unlock() / OnAcquired(bool)
                obj = "this";
                if (m.param_count == 1) require = 1;
            }
            if (field < 0) continue;
            Candidate c;
            c.t.method = owner.full() + "." + m.name + "(" + obj + ")";
            const u64 addr = codeOf(m, reason);
            if (!addr) {
                r.log.push_back("  left out " + c.t.method + ": " + reason);
                continue;
            }
            c.t.address = addr;
            c.t.arg_register = reg;
            c.t.id_field = field;
            c.t.require_true = require;
            c.t.first_instruction = img.rd32(addr);
            c.rank = rankOf(m.name, owner.full());
            // The console's own layer (SUPERHOT's SystemAchievement / SwitchAchievement): every unlock reaches it.
            const std::string on = lower(owner.name);
            if (!contains(lower(owner.full()), "platform") &&
                (contains(on, "system") || contains(on, "switch") || contains(on, "nintendo"))) {
                c.rank += 4;
            }
            r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr) + " (achievement object, id string at +" +
                            hexOf(static_cast<u64>(field)) + ")");
            by_object.push_back(c);
        }
        bool strong = false;
        for (const auto& b : best) {
            const std::string l = lower(b.t.method);
            strong |= contains(l, "unlock") || contains(l, "award") || contains(l, "grant");
        }
        if (!by_object.empty() && (best.empty() || !strong)) {
            if (!best.empty()) r.log.push_back("the enum's methods don't unlock by name: the achievement objects' ids instead");
            best = by_object;
            best_members.clear();
            best_enum.clear();
            takeNames({});
            if (ids.empty()) {
                r.why = "the game unlocks achievement objects by their id, but no ids are known: add its PC list (tools/fetch_steam.py)";
                return r;
            }
            r.log.push_back("string ids: " + std::to_string(ids.size()) + " known names (PC list, ids found in the game, names its code passes)");
        }
    }

    // 2. Otherwise methods taking the achievement's name (System.String): UnlockAchievement("ACH_X"), as PC ports do.
    if (best.empty()) {
        s32 string_type = -1;
        std::map<s32, size_t> type_of;
        for (size_t t = 0; t < md.typeCount(); ++t) {
            const il2cpp::TypeDef td = md.type(t);
            type_of.emplace(td.byval_type, t);
            if (td.name == "String" && td.ns == "System") string_type = td.byval_type;
        }
        // A parameter in one x register for sure: a class (not a struct, enum, float or generic instance).
        auto oneRegister = [&](s32 type) {
            const auto it = type_of.find(type);
            if (it == type_of.end()) return false;
            const il2cpp::TypeDef td = md.type(it->second);
            const auto up = type_of.find(td.parent_type);
            if (up == type_of.end()) return td.ns == "System" && td.name == "Object";
            const il2cpp::TypeDef p = md.type(up->second);
            return !(p.ns == "System" && (p.name == "ValueType" || p.name == "Enum"));
        };
        for (size_t i = 0; i < md.methodCount() && string_type >= 0; ++i) {
            const il2cpp::MethodDef m = md.method(i);
            // The id: the string parameter named like one (SetAchievement(saveData, achievement)), else the first.
            // Only while every earlier parameter takes one x register (a class): then the string is in x(j+1).
            int k = -1;
            for (u16 j = 0; j < m.param_count && j < 7; ++j) {
                const il2cpp::ParamDef pj = md.param(static_cast<size_t>(m.param_start) + j);
                if (pj.type == string_type &&
                    (k < 0 || (idLikeParam(pj.name) && !idLikeParam(md.param(static_cast<size_t>(m.param_start + k)).name)))) {
                    k = j;
                }
                if (pj.type != string_type && !oneRegister(pj.type)) break;
            }
            if (k < 0) continue;
            const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
            const std::string where = lower(owner.full() + "." + m.name);
            if (!analyzer::achievementWord(where)) continue;
            Candidate c;
            c.t.method = owner.full() + "." + m.name + "(" + md.param(static_cast<size_t>(m.param_start + k)).name + ")";
            std::string reason;
            if (!unlocks(m, owner.full(), reason)) continue;   // too many to log
            if (m.flags & 0x400) {
                r.log.push_back("  left out " + c.t.method + ": abstract");
                continue;
            }
            const u64 addr = codeOf(m, reason);
            if (!addr) {
                r.log.push_back("  left out " + c.t.method + ": " + reason);
                continue;
            }
            if (deadStub(m, addr)) {
                r.log.push_back("  left out " + c.t.method + ": empty and never called (the calls to it were compiled away)");
                continue;
            }
            c.t.address = addr;
            c.t.arg_register = argOf(m, addr, static_cast<u32>(k));
            c.t.first_instruction = img.rd32(addr);
            c.rank = rankOf(m.name, owner.full());
            r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr) + " (string id" +
                            (k ? ", x" + std::to_string(c.t.arg_register) : std::string()) + ")");
            best.push_back(c);
        }
        // 3. Otherwise methods taking a plain number (System.Int32): Unlock(int trophyId), OnTrophyUnlock(int id).
        //    The achievements are numbers 0..N: N from the PC list when there is one, else 64.
        if (best.empty()) {
            s32 int_type = -1;
            for (size_t t = 0; t < md.typeCount() && int_type < 0; ++t) {
                const il2cpp::TypeDef td = md.type(t);
                if (td.name == "Int32" && td.ns == "System") int_type = td.byval_type;
            }
            std::string param_name;
            for (size_t i = 0; i < md.methodCount() && int_type >= 0; ++i) {
                const il2cpp::MethodDef m = md.method(i);
                if (m.param_count < 1 || m.param_count > 2) continue;
                const il2cpp::ParamDef p = md.param(static_cast<size_t>(m.param_start));
                if (p.type != int_type || !idLikeParam(p.name)) continue;
                const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
                if (!analyzer::achievementWord(lower(owner.full() + "." + m.name))) continue;
                Candidate c;
                c.t.method = owner.full() + "." + m.name + "(" + p.name + ")";
                std::string reason;
                if (!unlocks(m, owner.full(), reason)) continue;
                if (m.flags & 0x400) {
                    r.log.push_back("  left out " + c.t.method + ": abstract");
                    continue;
                }
                const u64 addr = codeOf(m, reason);
                if (!addr) {
                    r.log.push_back("  left out " + c.t.method + ": " + reason);
                    continue;
                }
                if (deadStub(m, addr)) {
                    r.log.push_back("  left out " + c.t.method + ": empty and never called (the calls to it were compiled away)");
                    continue;
                }
                c.t.address = addr;
                c.t.arg_register = argOf(m, addr, 0);
                c.t.first_instruction = img.rd32(addr);
                c.rank = rankOf(m.name, owner.full());
                r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr) + " (number id in w" +
                                std::to_string(c.t.arg_register) + ")");
                if (param_name.empty()) param_name = p.name;
                best.push_back(c);
            }
            // None left: a called method of a trophy / achievement class that takes one number and sets that element of
            // a flag array to 1, whatever its name (Phoenix Wright Trilogy: TrophyCtrl.set_tropthy(int), reached by
            // every trophy, after TrophyManager.UnlockTrophy was emptied).
            if (best.empty()) {
                ensureCallers();
                for (size_t i = 0; i < md.methodCount() && int_type >= 0; ++i) {
                    const il2cpp::MethodDef m = md.method(i);
                    if (m.param_count != 1 || m.declaring_type < 0 || m.name.find('<') != std::string::npos) continue;
                    const il2cpp::ParamDef p = md.param(static_cast<size_t>(m.param_start));
                    if (p.type != int_type) continue;
                    const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
                    if (!analyzer::achievementWord(lower(owner.full()))) continue;
                    const std::string l = lower(m.name);
                    if (l.rfind("get", 0) == 0 || l.rfind("is", 0) == 0 || l.rfind("has", 0) == 0 || contains(l, "reset") ||
                        contains(l, "clear") || contains(l, "debug") || contains(l, "copy")) {
                        continue;
                    }
                    std::string reason;
                    const u64 addr = codeOf(m, reason);
                    if (!addr || callers.find(addr) == callers.end()) continue;
                    const u32 reg = argOf(m, addr, 0);
                    if (!setsFlagByParam(img, addr, reg)) continue;
                    Candidate c;
                    c.t.method = owner.full() + "." + m.name + "(" + p.name + ")";
                    c.t.address = addr;
                    c.t.arg_register = reg;
                    c.t.first_instruction = img.rd32(addr);
                    c.rank = rankOf(m.name, owner.full());
                    r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr) + " (number id in w" + std::to_string(reg) +
                                    ": sets that element of a flag array to 1, called " +
                                    std::to_string(callers[addr].size()) + " time(s))");
                    if (param_name.empty()) param_name = p.name;
                    best.push_back(c);
                }
            }
            if (best.empty()) {
                r.why = "no method with code on Switch takes an achievement enum, name or number and unlocks (see the log)";
                return r;
            }
            // Slots: the PC list's count (only its ids: the ids found in the game's files are other names), or its top
            // number + 1 when its ids are numbered (Steam's SUMMARY_ACHIEVEMENTS_01..30: ids up to 30, 31 slots).
            size_t n = 0;
            long long top = -1;
            bool numbered = true;
            std::string prefix;
            for (size_t k = 0; k < string_ids.size() && k < list_ids; ++k) {
                const std::string& id = string_ids[k];
                if (id.empty()) continue;
                ++n;
                size_t d = id.size();
                while (d > 0 && std::isdigit(static_cast<unsigned char>(id[d - 1]))) --d;
                if (d == id.size() || id.size() - d > 6 || (n > 1 && id.compare(0, d, prefix) != 0) || (n > 1 && d != prefix.size())) {
                    numbered = false;
                } else {
                    if (n == 1) prefix = id.substr(0, d);
                    top = std::max(top, std::atoll(id.c_str() + d));
                }
            }
            if (numbered && n >= 2 && top >= static_cast<long long>(n) && top < 1000) n = static_cast<size_t>(top) + 1;
            if (n < 2 || n > 1000) n = 64;
            best_enum = "System.Int32 " + param_name;
            for (size_t k = 0; k < n; ++k) best_members.push_back(il2cpp::EnumMember{"ACHIEVEMENT_" + std::to_string(k), static_cast<s64>(k)});
            r.log.push_back("number ids: " + std::to_string(n) + " (" +
                            (n == 64 && std::min(string_ids.size(), list_ids) < 2 ? "no PC list: 0 to 63"
                             : numbered && top + 1 == static_cast<long long>(n) ? "the PC list's top number + 1"
                                                                                 : "the PC list's count") + ")");
        } else {
            std::vector<std::pair<u64, u32>> targets;
            for (const auto& c : best) targets.emplace_back(c.t.address, c.t.arg_register);
            takeNames(targets);
            if (ids.empty()) {
                r.why = "the game unlocks by name, but no names are known: add its PC list (tools/fetch_steam.py)";
                return r;
            }
            r.log.push_back("string ids: " + std::to_string(ids.size()) + " known names (PC list, ids found in the game, names its code passes)");
        }
    }
    }   // il2cpp
    std::stable_sort(best.begin(), best.end(), [](const Candidate& a, const Candidate& b) { return a.rank > b.rank; });
    if (best.size() > kMaxIl2cppHooks) best.resize(kMaxIl2cppHooks);
    const bool by_name = !ids.empty();

    // Memory: counter (u32) [+ last hash (u32)] + one bit per achievement.
    u32 nbits;
    if (by_name) {
        const RamPlan ram = planRam(img.end, ram_end, true, ids.size());
        r.counter = ram.counter;
        r.bits = ram.bits;
        if (!ram.note.empty()) r.log.push_back(ram.note);
        const u64 room = ram.room_bits;
        if (ids.size() > room && room > 0) {
            r.log.push_back("only " + std::to_string(room) + " of " + std::to_string(ids.size()) +
                            " names fit in the free memory after .bss (the PC list's first)");
            ids.resize(static_cast<size_t>(room));
        }
        nbits = static_cast<u32>(std::min<size_t>(ids.size(), kMaxValue));
    } else {
        s64 max_value = 0;
        for (const auto& m : best_members) max_value = std::max(max_value, m.value);
        nbits = static_cast<u32>(max_value) + 1;
        const RamPlan ram = planRam(img.end, ram_end, false, nbits);
        r.counter = ram.counter;
        r.bits = ram.bits;
        if (!ram.note.empty()) r.log.push_back(ram.note);
    }
    if (!ramCheck(r, ram_end, nbits, by_name)) {
        r.why = "no free memory after .bss for the bit array (" + std::to_string(ram_end - r.bits) + " bytes, " +
                std::to_string((nbits + 7) / 8) + " needed)";
        return r;
    }
    // Code: per hook its cave; by name, the hash table makes each cave longer, so as many ids as fit.
    std::vector<u32> table;
    if (by_name) {
        const u64 room = cave_end > cave_start ? cave_end - cave_start : 0;
        // Short plain words found in the game ("run", "steam", "epic") last: real ids have capitals, digits or "_".
        std::stable_partition(ids.begin(), ids.end(), [](const std::string& id) {
            return id.size() > 8 || std::any_of(id.begin(), id.end(), [](char ch) { return !(ch >= 'a' && ch <= 'z'); });
        });
        // The code of one hook without its table, measured (its moved instruction at worst 4 words), 16-aligned.
        u64 per_hook_code = 112 * 4;
        if (!name_blocks) {
            per_hook_code = 0;
            for (const auto& b : best) {
                const u64 n = stringCaveCode(cave_start, r.counter, r.bits, b.t.arg_register, {}, 0xD503201Fu, cave_start + 4,
                                             b.t.id_field, b.t.require_true).size();
                per_hook_code = std::max<u64>(per_hook_code, (n + 4) * 4 + 16);
            }
        }
        size_t fit = 0;
        if (room > best.size() * per_hook_code) fit = static_cast<size_t>((room / best.size() - per_hook_code) / 4);
        u64 lo = 0, hi = 0, dead = 0;
        if (fit < ids.size() && !metadata.empty() &&
            spareRoom(img, metadata, best.size() * per_hook_code + ids.size() * 8, lo, hi, dead, r.log) && hi - lo > room) {
            cave_start = lo;   // Nine Sols: no room after .text, but debug code nothing calls
            cave_end = hi;
            spare_entry = dead;
            const u64 more = hi - lo;
            fit = more > best.size() * per_hook_code ? static_cast<size_t>((more / best.size() - per_hook_code) / 4) : 0;
        }
        if (fit < ids.size()) {
            while (best.size() > 1 && fit < ids.size()) {   // fewer hooks, more ids
                best.pop_back();
                fit = room > best.size() * per_hook_code ? static_cast<size_t>((room / best.size() - per_hook_code) / 4) : 0;
            }
            if (fit < ids.size()) {
                r.log.push_back("only " + std::to_string(fit) + " of " + std::to_string(ids.size()) + " names fit after .text");
                ids.resize(fit);
            }
        }
        if (ids.size() < 1) {
            r.why = "no free space after .text for the hook code";
            return r;
        }
        nbits = static_cast<u32>(ids.size());
        for (const auto& s : ids) table.push_back(name_blocks ? ueNameHash(s) : stringHash(s));
    } else if (cave_start + best.size() * kCaveStride > cave_end) {
        r.why = "no free space after .text for the hook code";
        return r;
    }

    // IPS32: per hook, the branch at the method's entry and its cave. First with the direct report (its routine at
    // the start of the room, longer caves); when that doesn't fit what the plain caves fit, without it.
    const std::vector<Target> chosen = [&] { std::vector<Target> v; for (const auto& b : best) v.push_back(b.t); return v; }();
    const size_t log_before = r.log.size();
    bool placed = false;
    for (int pass = 0; pass < 2 && !placed; ++pass) {
        const bool with_report = pass == 0 && g_direct_report && r.build_id.size() >= 16;
        if (pass == 0 && !with_report) continue;
        r.log.resize(log_before);
        r.hooks.clear();
        r.resync.clear();
        r.resync_state = 0;
        r.reenabled.clear();
        const u64 report = with_report ? cave_start : 0;
        // The report's status words after the bits, when they fit in the free memory after .bss.
        const u64 status = (r.bits + (nbits + 7) / 8 + 15) & ~15ull;
        r.report_status = report && status + 16 <= ram_end ? status : 0;
        const char magic[] = "IPS32";
        r.ips.assign(magic, magic + 5);
        if (spare_entry) {
            std::vector<u8> ret;
            put32(ret, 0xD65F03C0u);
            ipsRecord(r.ips, spare_entry, ret);
        }
        u64 next = cave_start;
        if (report) {
            std::vector<u8> bytes;
            for (u32 w : reportCode(report, r.build_id, r.report_status)) put32(bytes, w);
            ipsRecord(r.ips, report, bytes);
            next += kReportSize;
        }
        bool fits = true;
        for (size_t i = 0; i < chosen.size(); ++i) {
            Target t = chosen[i];
            t.cave = next;
            const std::vector<u32> code =
                name_blocks ? ueNameCaveCode(t.cave, r.counter, r.bits, name_blocks, t.arg_register, true, table, t.first_instruction,
                                             t.address + 4, report)
                : by_name ? stringCaveCode(t.cave, r.counter, r.bits, t.arg_register, table, t.first_instruction, t.address + 4, t.id_field,
                                           t.require_true, report)
                        : t.mid ? midCaveCode(t.cave, r.counter, r.bits, t.arg_register, nbits, t.first_instruction, t.address + 4, report)
                        : caveCode(t.cave, r.counter, r.bits, t.arg_register, nbits, t.first_instruction, t.address + 4, report);
            next = (t.cave + code.size() * 4 + 15) & ~15ull;
            if (next > cave_end) {
                fits = false;
                break;
            }
            std::vector<u8> bytes;
            for (u32 w : code) put32(bytes, w);
            for (size_t o = 0; o < bytes.size(); o += 0xFFF0) {   // IPS records hold at most 64 KB
                ipsRecord(r.ips, t.cave + o, std::vector<u8>(bytes.begin() + static_cast<long>(o),
                                                             bytes.begin() + static_cast<long>(std::min(bytes.size(), o + 0xFFF0))));
            }
            std::vector<u8> branch;
            put32(branch, 0x14000000u | (static_cast<u32>((static_cast<s64>(t.cave) - static_cast<s64>(t.address)) / 4) & 0x3FFFFFFu));
            ipsRecord(r.ips, t.address, branch);
            r.hooks.push_back(t);
        }
        if (!fits) {
            if (report) continue;
            r.why = "no free space after .text for the hook code";
            return r;
        }
        if (!metadata.empty() && md.methodCount()) {
            addReenable(img, md, r);
            addResync(img, md, r, next, cave_end, ram_end, nbits);
            if (report && r.resync.empty() &&
                std::any_of(r.log.begin() + static_cast<long>(log_before), r.log.end(),
                            [](const std::string& l) {
                                return l.rfind("resync: left out", 0) == 0 && l.find(": no room after .text") != std::string::npos;
                            }))
                continue;   // the report took the resync's room: the resync matters more
        }
        if (report) r.log.push_back("direct report: routine at " + hexOf(report) + " (TrophyNX's tnx:hook port; the bits stay)");
        placed = true;
    }
    const char eof[] = "EEOF";
    r.ips.insert(r.ips.end(), eof, eof + 4);

    if (by_name) {
        r.by_name = true;
        r.enum_name = name_blocks ? "names (Unreal FName)" : "names (System.String)";
        for (size_t i = 0; i < ids.size(); ++i) {
            r.achievements.push_back(Achievement{ids[i], static_cast<s64>(i), std::string(), std::string(), false});
        }
    } else {
        r.enum_name = best_enum;
        for (const auto& m : best_members) r.achievements.push_back(Achievement{m.name, m.value, std::string(), std::string(), false});
    }
    r.log.push_back("hooked " + std::to_string(r.hooks.size()) + " method(s); counter at main+" + hexOf(r.counter) +
                    (by_name ? ", last name's hash at main+" + hexOf(r.counter + 4) : std::string()) +
                    ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

// ---- GameMaker (YYC) event hooks and recording ------------------------------------------------------------------
// A YYC game's scripts and object events are C++ functions, listed in main by name ({"gml_Object_obj_cat_Step_0",
// code} pairs). Ports often drop the achievement calls, but the events that earned them are still there: an events
// file maps achievement ids to such functions, and each hook sets its own bit when its function runs. Recording
// hooks most of them with one 8-bit run counter each, to find which ones an action runs.

namespace {

struct GmFunc {
    std::string name;
    u64 code = 0;
};

// GameMaker's function table, sorted by code (one entry per address: identical functions can be merged).
std::vector<GmFunc> gmTable(const Image& img) {
    const Relocs rel(img);
    const u64 text_end = img.text_off + img.text_size;
    std::vector<GmFunc> table;
    for (const auto& x : img.relative) {
        if (x.second < img.ro_off || x.second + 4 > img.ro_off + img.ro_size) continue;
        if (std::memcmp(&img.mem[x.second], "gml_", 4) != 0) continue;
        const u64 code = rel.at(x.first + 8);
        if (code <= img.text_off || code >= text_end) continue;   // .text starts at 0: 0 is no code
        table.push_back(GmFunc{cstrAt(img, x.second, 256), code});
    }
    std::sort(table.begin(), table.end(), [](const GmFunc& a, const GmFunc& b) {
        return a.code != b.code ? a.code < b.code : a.name < b.name;
    });
    table.erase(std::unique(table.begin(), table.end(), [](const GmFunc& a, const GmFunc& b) { return a.code == b.code; }),
                table.end());
    return table;
}

struct Region {
    u64 lo = 0, hi = 0;   // where cave code may go
    u64 dead = 0;         // a dead script's entry (becomes a bare ret), 0 after .text
};

}  // namespace

// Debug, Cheat, Test or Dbg as a whole word of the name (DebugDraw, CheatManager, Tests; not TextEditor, Latest).
bool spareWord(const std::string& name) {
    const std::string l = lower(name);
    for (const char* w : {"debug", "cheat", "test", "dbg"}) {
        const size_t n = std::strlen(w);
        for (size_t at = l.find(w); at != std::string::npos; at = l.find(w, at + 1)) {
            const bool starts = at == 0 || !std::isalpha(static_cast<unsigned char>(name[at - 1])) ||
                                (name[at] >= 'A' && name[at] <= 'Z');
            const size_t e = at + n;
            const bool ends = e >= name.size() || !(name[e] >= 'a' && name[e] <= 'z') ||
                              (name[e] == 's' && (e + 1 >= name.size() || !(name[e + 1] >= 'a' && name[e + 1] <= 'z')));
            if (starts && ends) return true;
        }
    }
    return false;
}

namespace {

// A debug / cheat / editor / test function that may give its bytes to hook code: its name, and how many pointers
// may refer to it (a Unity method's table entry: 1; native code: 0, a vtable entry would mean hidden calls).
struct SpareName {
    std::string name;
    size_t pointers = 0;
};

// Room for hook code: after .text, then outdated scripts nothing calls ("old" as a word of the name, not a
// dialogue: scripts can still be run by index, dialogues are), largest first, until `need` bytes are found.
std::vector<Region> codeRegions(const Image& img, const std::vector<GmFunc>& table, u64 need, std::vector<std::string>& log,
                                const std::map<u64, SpareName>* names = nullptr) {
    std::vector<Region> out;
    const u64 text_end = img.text_off + img.text_size;
    const u64 after = (text_end + 15) & ~15ull;
    u64 have = 0;
    if (img.ro_off > after + 64) {
        out.push_back(Region{after, img.ro_off, 0});
        have += img.ro_off - after;
    }
    if (have >= need) return out;
    std::vector<std::pair<u64, u64>> branches;   // (target, source) of every b / bl
    for (u64 a = img.text_off; a + 4 <= text_end; a += 4) {
        const u32 w = img.rd32(a);
        if ((w & 0x7C000000u) == 0x14000000u) branches.emplace_back(a + static_cast<u64>(branchOffset(w)), a);
    }
    std::sort(branches.begin(), branches.end());
    std::vector<std::pair<u64, size_t>> dead;   // size, table index
    for (size_t k = 0; k + 1 < table.size(); ++k) {
        const std::string l = lower(table[k].name);
        if (l.rfind("gml_script_", 0) != 0 || !contains(l + "_", "_old_") || contains(l, "dialogue")) continue;
        const u64 a = table[k].code, size = table[k + 1].code - a;
        if (size < 256) continue;
        size_t ptrs = 0, from_outside = 0;
        for (const auto& x : img.relative) ptrs += x.second >= a && x.second < a + size;
        for (auto it = std::lower_bound(branches.begin(), branches.end(), std::pair<u64, u64>(a, 0));
             it != branches.end() && it->first < a + size; ++it) {
            from_outside += it->second < a || it->second >= a + size;
        }
        if (ptrs == 1 && from_outside == 0) dead.emplace_back(size, k);
    }
    std::sort(dead.rbegin(), dead.rend());
    for (const auto& d : dead) {
        if (have >= need) break;
        const GmFunc& f = table[d.second];
        out.push_back(Region{f.code + 16, f.code + d.first, f.code});
        have += d.first - 16;
        log.push_back("code in " + f.name + " (" + hexOf(d.first) + " bytes, never called)");
    }
    if (have >= need || !names || names->empty()) return out;
    // Any engine with names (Unity methods, C# port methods, native symbols, Unreal functions): debug, cheat,
    // editor and test functions nothing branches to and at most one pointer refers to (a method table's). A
    // function ends where the next named one or the next branch target starts. Its entry becomes a ret, so a call
    // nobody expected returns at once.
    std::vector<u64> starts;
    for (const auto& n : *names) starts.push_back(n.first);
    for (const auto& b : branches) starts.push_back(b.first);
    std::vector<u64> ptr_targets;
    for (const auto& x : img.relative) {
        if (x.second >= img.text_off && x.second < text_end) ptr_targets.push_back(x.second);
    }
    std::sort(ptr_targets.begin(), ptr_targets.end());
    starts.insert(starts.end(), ptr_targets.begin(), ptr_targets.end());   // functions only pointed to start too
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    std::vector<std::tuple<u64, u64, std::string>> spare;   // size, start, name
    for (const auto& n : *names) {
        if (!spareWord(n.second.name)) continue;
        const u64 a = n.first;
        if (a < img.text_off || a >= text_end) continue;
        auto next = std::upper_bound(starts.begin(), starts.end(), a);
        const u64 end = next == starts.end() ? text_end : *next;
        if (end - a < 256 || end - a > 0x100000) continue;
        // The last instruction before the next start must end the function (ret or b): no fall-through.
        const u32 last = img.rd32(end - 4);
        if (last != 0xD65F03C0u && (last & 0xFC000000u) != 0x14000000u && last != 0xD503201Fu) continue;
        size_t from_outside = 0;
        for (auto it = std::lower_bound(branches.begin(), branches.end(), std::pair<u64, u64>(a, 0));
             it != branches.end() && it->first < end; ++it) {
            from_outside += it->second < a || it->second >= end;
        }
        const size_t ptrs = static_cast<size_t>(std::lower_bound(ptr_targets.begin(), ptr_targets.end(), end) -
                                                std::lower_bound(ptr_targets.begin(), ptr_targets.end(), a));
        if (from_outside == 0 && ptrs <= n.second.pointers) spare.emplace_back(end - a, a, n.second.name);
    }
    std::sort(spare.rbegin(), spare.rend());
    for (const auto& sp : spare) {
        if (have >= need) break;
        const u64 size = std::get<0>(sp), a = std::get<1>(sp);
        out.push_back(Region{a + 16, a + size, a});
        have += size - 16;
        log.push_back("code in " + std::get<2>(sp) + " (" + hexOf(size) + " bytes, debug code never called)");
    }
    return out;
}

bool buildId(const Image& img, Result& r) {
    int n = 32;
    while (n > 8 && img.build_id[n - 1] == 0) --n;
    char b[3];
    for (int i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b), "%02X", img.build_id[i]);
        r.build_id_full += b;
        if (i < 8) r.build_id += b;
    }
    return true;
}

// Puts each hook's cave in the regions (in order) and writes the IPS: entry branch + cave, dead entries as ret.
// code(i, cave, report) gives hook i's cave code. Hooks that don't fit are dropped (fit tells how many did).
// reports: first with the direct report (reportCode at the first region's start), kept only when every hook the
// plain caves fit still fits.
template <typename CodeOf>
bool placeHooks(Result& r, std::vector<Target>& targets, const std::vector<Region>& regions, CodeOf code, size_t& fit,
                bool reports = true) {
    const size_t hooks_before = r.hooks.size();
    auto place = [&](u64 report) {
        const char magic[] = "IPS32";
        r.ips.assign(magic, magic + 5);
        r.hooks.resize(hooks_before);
        for (const Region& g : regions) {
            if (!g.dead) continue;
            std::vector<u8> ret;
            put32(ret, 0xD65F03C0u);
            ipsRecord(r.ips, g.dead, ret);
        }
        size_t region = 0;
        u64 next = regions.empty() ? 0 : regions[0].lo;
        if (report) {
            if (regions.empty() || regions[0].lo + kReportSize > regions[0].hi) return static_cast<size_t>(0);
            std::vector<u8> bytes;
            for (u32 w : reportCode(report, r.build_id)) put32(bytes, w);
            ipsRecord(r.ips, report, bytes);
            next += kReportSize;
        }
        size_t n = 0;
        for (size_t i = 0; i < targets.size(); ++i) {
            Target& t = targets[i];
            std::vector<u32> c = code(i, next, report);
            while (region < regions.size() && next + c.size() * 4 > regions[region].hi) {
                if (++region < regions.size()) next = regions[region].lo;
                c = code(i, next, report);
            }
            if (region >= regions.size()) break;
            t.cave = next;
            next += c.size() * 4;
            std::vector<u8> bytes;
            for (u32 w : c) put32(bytes, w);
            ipsRecord(r.ips, t.cave, bytes);
            std::vector<u8> branch;
            put32(branch, 0x14000000u | (static_cast<u32>((static_cast<s64>(t.cave) - static_cast<s64>(t.address)) / 4) & 0x3FFFFFFu));
            ipsRecord(r.ips, t.address, branch);
            r.hooks.push_back(t);
            ++n;
        }
        const char eof[] = "EEOF";
        r.ips.insert(r.ips.end(), eof, eof + 4);
        return n;
    };
    fit = place(0);
    if (reports && g_direct_report && fit && r.build_id.size() >= 16 && !regions.empty()) {
        const std::vector<u8> plain_ips = r.ips;
        const std::vector<Target> plain_hooks = r.hooks, plain_targets = targets;
        if (place(regions[0].lo) >= fit) {
            r.log.push_back("direct report: routine at " + hexOf(regions[0].lo) + " (TrophyNX's tnx:hook port; the bits stay)");
        } else {
            r.ips = plain_ips;
            r.hooks = plain_hooks;
            targets = plain_targets;
        }
    }
    return fit > 0;
}

} // namespace

std::vector<u32> eventCaveCode(u64 cave, u64 counter, u64 bits, u32 bit, u32 displaced, u64 back, u64 report) {
    std::vector<u32> c;
    const s64 page = static_cast<s64>((counter & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
    const u32 immlo = static_cast<u32>(page) & 3, immhi = (static_cast<u32>(page) >> 2) & 0x7FFFF;
    const u32 byte = static_cast<u32>(bits - counter) + bit / 8;   // < 4096
    const u32 immr = (32 - bit % 8) % 32;                           // orr #(1 << bit%8): one 1, rotated
    c.push_back(0x90000000u | (immlo << 29) | (immhi << 5) | 9);                          // adrp x9, counter
    c.push_back(0x91000000u | (static_cast<u32>(counter & 0xFFF) << 10) | (9 << 5) | 9);  // add  x9, x9, :lo12:counter
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000000u | (1 << 10) | (10 << 5) | 10);                               // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    c.push_back(0x39400000u | (byte << 10) | (9 << 5) | 11);                             // ldrb w11, [x9, #byte]
    if (report) c.push_back(0x72000000u | (immr << 16) | (11 << 5) | 31);                // tst  w11, #bit
    c.push_back(0x32000000u | (immr << 16) | (11 << 5) | 11);                            // orr  w11, w11, #bit
    c.push_back(0x39000000u | (byte << 10) | (9 << 5) | 11);                             // strb w11, [x9, #byte]
    appendReport(c, cave, report, byte, static_cast<s32>(1u << (bit % 8)));
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    return c;
}

bool parseEvents(const std::string& text, std::vector<EventSpec>& out, std::string& why) {
    out.clear();
    auto trim = [](std::string s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
        size_t b = 0;
        while (b < s.size() && (s[b] == ' ' || s[b] == '\t')) ++b;
        return s.substr(b);
    };
    size_t at = 0;
    int line_no = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        const std::string line = trim(text.substr(at, nl - at));
        at = nl + 1;
        ++line_no;
        if (line.empty() || line[0] == '#') continue;
        const size_t p1 = line.find('|');
        if (p1 == std::string::npos) {
            why = "line " + std::to_string(line_no) + ": expected \"id | function\"";
            return false;
        }
        const size_t p2 = line.find('|', p1 + 1);
        EventSpec e;
        e.id = trim(line.substr(0, p1));
        e.function = trim(line.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1));
        if (p2 != std::string::npos) e.note = trim(line.substr(p2 + 1));
        if (e.id.empty() || e.function.empty()) {
            why = "line " + std::to_string(line_no) + ": empty id or function";
            return false;
        }
        out.push_back(e);
    }
    if (out.empty()) why = "no events in the file";
    return !out.empty();
}

// Unity: "Class.Method" or "Namespace.Class.Method" (an optional "/N" picks among overloads by parameter count),
// to its code through il2cpp's method pointers. 0 with a reason when it's missing, ambiguous or has no own code.
static u64 unityMethodCode(const Image& img, const il2cpp::Metadata& md, const std::string& spec, std::string& reason) {
    std::string name = spec;
    int want_params = -1;
    const size_t slash = name.rfind('/');
    if (slash != std::string::npos && slash + 1 < name.size() &&
        name.find_first_not_of("0123456789", slash + 1) == std::string::npos) {
        want_params = std::atoi(name.c_str() + slash + 1);
        name.resize(slash);
    }
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) {
        reason = "not Class.Method";
        return 0;
    }
    const std::string type = name.substr(0, dot), method = name.substr(dot + 1);
    std::vector<il2cpp::MethodDef> found;
    for (size_t i = 0; i < md.methodCount(); ++i) {
        const il2cpp::MethodDef m = md.method(i);
        if (m.name != method || (want_params >= 0 && m.param_count != static_cast<u32>(want_params))) continue;
        const il2cpp::TypeDef t = md.type(static_cast<size_t>(m.declaring_type));
        if (t.name == type || t.full() == type) found.push_back(m);
    }
    if (found.empty()) {
        reason = "no such method in global-metadata.dat";
        return 0;
    }
    if (found.size() > 1) {
        reason = std::to_string(found.size()) + " methods match (add /N, N = its parameter count)";
        return 0;
    }
    return unityCodeOf(img, md, found[0], reason);
}

// A method's code, from its row in its image's method pointer table (or the old global table).
static u64 unityCodeOf(const Image& img, const il2cpp::Metadata& md, const il2cpp::MethodDef& m, std::string& reason) {
    Module mod;
    u64 slot;
    if (md.methodIndexUsable()) {
        s32 top = -1;
        for (size_t i = 0; i < md.methodCount(); ++i) top = std::max(top, md.method(i).method_index);
        if (!findGlobalTable(img, static_cast<u32>(top + 1), mod) || m.method_index < 0 ||
            static_cast<u32>(m.method_index) >= mod.count) {
            reason = "no method pointer for it";
            return 0;
        }
        slot = static_cast<u32>(m.method_index);
    } else {
        const std::string image = md.imageOfType(m.declaring_type);
        const u32 row = m.token & 0xFFFFFF;
        if (!findModule(img, image, mod) || row == 0 || row > mod.count) {
            reason = "no method table for " + image;
            return 0;
        }
        slot = row - 1;
    }
    const u64 addr = img.rd64(mod.pointers + slot * 8);
    if (addr < img.text_off || addr >= img.text_off + img.text_size) {
        reason = "no code on Switch";
        return 0;
    }
    size_t shared = 0;
    for (u32 k = 0; k < mod.count; ++k) shared += img.rd64(mod.pointers + k * 8ull) == addr;
    if (shared > 1) {
        reason = "its code is shared with " + std::to_string(shared - 1) + " other method(s)";
        return 0;
    }
    return addr;
}

static std::map<u64, std::string> managedMethodNames(const Image& img);

Result makeEvents(const std::string& main_nso, const std::vector<EventSpec>& events, const std::vector<u8>& metadata) {
    Result r;
    r.engine = "events";
    Image img;
    if (!loadImage(main_nso, img, r.why)) return r;
    buildId(img, r);
    const std::vector<GmFunc> table = gmTable(img);
    if (!table.empty()) r.log.push_back("GameMaker: " + std::to_string(table.size()) + " named scripts and events in main");
    const u64 text_end = img.text_off + img.text_size;
    // Unreal: every UFUNCTION's {name, exec thunk} pair (FNameNativePtrPair); the thunk runs whenever Blueprints
    // (or the game's own script VM) call the function.
    std::vector<std::pair<std::string, u64>> ue;
    {
        std::vector<u64> slots;
        for (const auto& x : img.relative) slots.push_back(x.first);
        std::sort(slots.begin(), slots.end());
        for (const auto& x : img.relative) {
            if ((x.first & 7) || x.second < img.ro_off || x.second >= img.ro_off + img.ro_size) continue;
            if (!std::binary_search(slots.begin(), slots.end(), x.first + 8)) continue;
            const u64 code = img.rd64(x.first + 8);
            if (code < img.text_off || code >= text_end || !readsX1(img, code)) continue;
            bool wanted = false;
            const std::string name = cstrAt(img, x.second, 160);
            for (const auto& e : events) wanted |= e.function == name;
            if (wanted) ue.push_back({name, code});
        }
    }

    il2cpp::Metadata md;
    bool unity = false;
    if (!metadata.empty()) {
        std::string mwhy;
        unity = md.load(metadata, mwhy);
        r.log.push_back(unity ? "Unity: global-metadata.dat v" + std::to_string(md.version()) + ", " +
                                    std::to_string(md.methodCount()) + " methods"
                              : "Unity: global-metadata.dat not read: " + mwhy);
    }

    std::vector<Target> targets;
    std::vector<u32> bit_of;
    std::multimap<std::string, u64> named;   // native symbols and C# port methods, by full name
    bool named_ready = false;
    for (size_t i = 0; i < events.size(); ++i) {
        const EventSpec& e = events[i];
        u64 code = 0;
        std::string how;
        if (unity && e.function.find('.') != std::string::npos && e.function.rfind("main+", 0) != 0) {
            std::string reason;
            code = unityMethodCode(img, md, e.function, reason);
            if (!code) {
                r.log.push_back("  " + e.id + ": " + e.function + ": " + reason);
                continue;
            }
            how = "Unity method";
        }
        // "main+0x1234" / "0x1234": any function of any game, by its offset in main (found by recording,
        // a disassembler or a symbol map).
        std::string f = e.function;
        if (f.rfind("main+", 0) == 0) f = f.substr(5);
        if (!code && f.size() > 2 && f[0] == '0' && (f[1] == 'x' || f[1] == 'X') &&
            f.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string::npos) {
            code = std::strtoull(f.c_str() + 2, nullptr, 16);
            how = "offset";
            if (code < img.text_off || code >= text_end || (code & 3)) {
                r.log.push_back("  " + e.id + ": " + e.function + " isn't code in main");
                continue;
            }
        }
        for (const auto& t : table) {
            if (!code && t.name == e.function) {
                code = t.code;
                how = "GameMaker";
            }
        }
        std::vector<u64> thunks;
        for (const auto& u : ue) {
            if (u.first == e.function && std::find(thunks.begin(), thunks.end(), u.second) == thunks.end()) thunks.push_back(u.second);
        }
        if (!code && thunks.size() == 1) {
            code = thunks[0];
            how = "Unreal exec thunk";
        } else if (!code && thunks.size() > 1) {
            r.log.push_back("  " + e.id + ": " + std::to_string(thunks.size()) + " Unreal functions are named " + e.function +
                            " (give its offset: main+0x...)");
            continue;
        }
        if (!code) {
            // The names recording shows for native games and C# ports: native symbols (Scope::Name, demangled)
            // and the C# runtime's method names. Read once, when a line needs them.
            if (!named_ready) {
                named_ready = true;
                for (u64 o = img.dynsym; img.dynsym_size && o + 24 <= img.dynsym + img.dynsym_size; o += 24) {
                    const u32 nm = img.rd32(o);
                    const u8 info = img.mem.size() > o + 4 ? img.mem[o + 4] : 0;
                    const u64 value = img.rd64(o + 8);
                    if ((info & 0xF) != 2 || value <= img.text_off || value >= text_end || nm >= img.dynstr_size) continue;
                    NativeName n;
                    if (demangleFirst(cstrAt(img, img.dynstr + nm, 512), n)) {
                        named.emplace(n.scope.empty() ? n.name : n.scope + "::" + n.name, value);
                    }
                }
                for (const auto& m : managedMethodNames(img)) named.emplace(m.second, m.first);
            }
            std::vector<u64> found;
            for (auto it = named.lower_bound(e.function); it != named.end() && it->first == e.function; ++it) {
                if (std::find(found.begin(), found.end(), it->second) == found.end()) found.push_back(it->second);
            }
            if (found.size() == 1) {
                code = found[0];
                how = "named function";
            } else if (found.size() > 1) {
                r.log.push_back("  " + e.id + ": " + std::to_string(found.size()) + " functions are named " + e.function +
                                " (give its offset: main+0x...)");
                continue;
            }
        }
        if (!code) {
            r.log.push_back("  " + e.id + ": " + e.function +
                            " isn't a GameMaker script, an Unreal, Unity, C# or native function name, or an offset in main");
            continue;
        }
        r.log.push_back("  " + e.id + ": " + e.function + " at " + hexOf(code) + " (" + how + ")");
        const u32 first = img.rd32(code);
        if (!movable(first)) {
            r.log.push_back("  " + e.id + ": " + e.function + " starts with a PC-relative instruction");
            continue;
        }
        Target t;
        t.method = e.function;
        t.address = code;
        t.first_instruction = first;
        targets.push_back(t);
        bit_of.push_back(static_cast<u32>(i));
        r.achievements.push_back(Achievement{e.id, static_cast<s64>(i), std::string(), std::string(), false});
    }
    if (targets.empty()) {
        r.why = "none of the events file's functions can be hooked (see the log)";
        return r;
    }
    // Memory: counter + one bit per line of the events file.
    {
        const RamPlan ram = planRam(img.end, img.mapped, false, events.size());
        r.counter = ram.counter;
        r.bits = ram.bits;
        if (!ram.note.empty()) r.log.push_back(ram.note);
    }
    if (!ramCheck(r, img.mapped, events.size(), false) || events.size() > 8 * 4000) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    const std::vector<Region> regions = codeRegions(img, table, targets.size() * 40, r.log);
    size_t fit = 0;
    placeHooks(r, targets, regions, [&](size_t i, u64 cave, u64 report) {
        return eventCaveCode(cave, r.counter, r.bits, bit_of[i], targets[i].first_instruction, targets[i].address + 4, report);
    }, fit);
    if (fit < targets.size()) {
        r.why = "no room for the hook code (" + std::to_string(fit) + " of " + std::to_string(targets.size()) +
                " fit): no free space after .text and not enough unused old scripts";
        return r;
    }
    r.enum_name = table.empty() ? "events" : "GameMaker events";
    r.log.push_back("hooked " + std::to_string(r.hooks.size()) + " event(s); counter at main+" + hexOf(r.counter) +
                    ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

std::vector<u32> recordCaveCode(u64 cave, u64 slot, u32 displaced, u64 back) {
    std::vector<u32> c;
    const s64 page = static_cast<s64>((slot & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
    const u32 immlo = static_cast<u32>(page) & 3, immhi = (static_cast<u32>(page) >> 2) & 0x7FFFF;
    const u32 lo = static_cast<u32>(slot & 0xFFF);
    c.push_back(0x90000000u | (immlo << 29) | (immhi << 5) | 9);   // adrp x9, slot
    c.push_back(0x39400000u | (lo << 10) | (9 << 5) | 10);         // ldrb w10, [x9, #:lo12:slot]
    c.push_back(0x11000000u | (1 << 10) | (10 << 5) | 10);         // add  w10, w10, #1
    c.push_back(0x39000000u | (lo << 10) | (9 << 5) | 10);         // strb w10, [x9, #:lo12:slot]
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    return c;
}

// Names that sound like a moment worth an achievement (for recording outside GameMaker).
int eventScore(const std::string& name) {
    const std::string l = lower(name);
    // Strong words name a moment worth an achievement; weak ones often name engine chores (Kill a sprite, Clear a
    // cache, Finish a load), so they only order names that have nothing better.
    static const char* const strong[] = {"achiev", "troph", "complete", "defeat", "victory", "boss",
                                         "collect", "reward", "ending", "credits", "chapter", "quest", "mission",
                                         "levelup", "level_up", "rankup", "discover", "rescue", "secret", "milestone",
                                         "progress", "challenge", "medal", "badge"};
    static const char* const weak[] = {"unlock", "finish", "kill", "win", "score", "stage", "perfect", "death", "die",
                                       "obtain", "acquire", "pickup", "craft", "purchase", "buy", "solve", "record"};
    static const char* const not_words[] = {"update", "tick", "draw", "render", "get_", "set_", "<", "ctor", "debug",
                                            "editor", "test", "serializ", "tostring", "equals", "hash", "compare",
                                            "dispose", "finalize", "invoke", "callback", "anim", "sound", "audio",
                                            "ui", "button", "hover", "tooltip", "cheat", "isunlocked", "iscomplete",
                                            "sublock", "cache", "cursor", "buffer", "thread", "request", "emitter",
                                            "sprite", "particle", "fade", "garbage", "texture", "shader", "mesh", "mouse",
                                            "notification", "client", "server", "voice", "permission", "physics",
                                            "montage", "input", "resources", "renderer", "vertex", "index", "kernel",
                                            "archive", "drive", "uuid", "lockmanager", "gamelocks", "controls"};
    for (const char* w : not_words) {
        if (contains(l, w)) return 0;
    }
    // Questions, also behind a Blueprint / Unreal prefix (BPF_IsUnlocked, K2_GetReward).
    std::string q = l;
    for (const char* pre : {"bpf_", "bpe_", "bp_", "k2_", "ue_"}) {
        if (q.rfind(pre, 0) == 0) q = q.substr(std::strlen(pre));
    }
    for (const char* pre : {"is", "has", "can", "get", "should", "was", "query", "check"}) {
        const size_t n = std::strlen(pre);
        const size_t at = l.size() - q.size() + n;   // the next character in the name
        if (q.rfind(pre, 0) == 0 && (at >= name.size() || !(name[at] >= 'a' && name[at] <= 'z'))) return 0;
    }
    // A word starts a word of the name (CamelCase, _ or ::): "Ending" in OnEnding, not in OnBlendingOut / Pending.
    // All-lowercase names have no word starts to check.
    bool camel = false;
    for (char ch : name) camel = camel || (ch >= 'A' && ch <= 'Z');
    // Short words must also end a word (Quest, Quests, not Question; Boss, Bosses), stems may go on (Achievement).
    static const char* const whole[] = {"quest", "win", "die", "buy", "boss", "ending", "score", "stage", "kill", "death",
                                        "medal", "badge", "reward", "credits"};
    auto ends = [&](size_t at) {
        auto lower_at = [&](size_t i) { return i < name.size() && name[i] >= 'a' && name[i] <= 'z'; };
        if (!lower_at(at)) return true;
        for (const char* tail : {"s", "es", "ed", "ing"}) {
            const size_t n = std::strlen(tail);
            if (l.compare(at, n, tail) == 0 && !lower_at(at + n)) return true;
        }
        return false;
    };
    auto has = [&](const char* w) {
        bool must_end = false;
        for (const char* x : whole) must_end = must_end || std::strcmp(x, w) == 0;
        for (size_t at = l.find(w); at != std::string::npos; at = l.find(w, at + 1)) {
            const char before = at ? name[at - 1] : '_';
            const bool starts = !camel || (name[at] >= 'A' && name[at] <= 'Z') ||
                                !((before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z'));
            if (starts && (!must_end || !camel || ends(at + std::strlen(w)))) return true;
        }
        return false;
    };
    int score = 0;
    for (const char* w : strong) score += has(w) ? 3 : 0;
    for (const char* w : weak) score += has(w) ? 1 : 0;
    return score;
}

// Library code that never holds a game's achievements (scopes / prefixes of native symbols).
bool libraryScope(const std::string& scope) {
    const std::string l = lower(scope);
    for (const char* w : {"fmod", "wwise", "ak::", "havok", "hk", "physx", "px", "bink", "std::", "nn::", "sce", "rapidjson",
                          "lua", "curl", "ssl", "imgui", "box2d", "bullet", "freetype", "png", "zlib", "visibility", "bsp",
                          "navmesh", "resource", "particle", "sprite", "thread", "errorstack", "allocator", "memory",
                          "ot::", "hb_", "icu", "eadp", "blaze", "eastl", "oodle", "crypto", "steam", "epic", "eos",
                          "mono", "il2cpp", "spine", "fbx", "json", "xml", "http", "socket", "net::", "cak", "ionic", "zip",
                          "newtonsoft", "sirenix", "dotween", "rewired", "fmodunity", "cinemachine", "tmpro", "pathfinding",
                          "microsoft", "system."}) {
        if (l.rfind(w, 0) == 0 || contains(l, (std::string("::") + w).c_str())) return true;
    }
    return false;
}

// Unity / Unreal recording: methods and UFUNCTIONs named like events, best first, one u8 counter each.
// A name whose function returns something, or that the runtime calls by itself: never spare room.
bool unsafeToEmpty(const std::string& method) {
    const std::string l = lower(method);
    for (const char* p : {"get", "is", "has", "try", "can", "should", "find", "to", "create", "make", "load", "check",
                          "parse", "compute", "calc", "count", "<"}) {
        if (l.rfind(p, 0) == 0) return true;
    }
    if (method.size() > 2 && l.compare(0, 2, "on") == 0 && method[2] >= 'A' && method[2] <= 'Z') return true;   // messages
    for (const char* w : {"ctor", "tostring", "equals", "hashcode", "compare", "invoke", "operator", "clone", "dispose",
                          "finalize", "awake", "start", "onenable", "ondisable", "update", "ongui", "ondestroy", "internal",
                          "callback", "handler"}) {
        if (contains(l, w)) return true;
    }
    return false;
}

static void recordTargets(const Image& img, const std::vector<u8>& metadata, std::vector<Target>& targets, std::string& what,
                          std::vector<std::string>& log, std::map<u64, SpareName>& names) {
    std::vector<std::pair<int, Target>> scored;
    const u64 text_end = img.text_off + img.text_size;
    il2cpp::Metadata md;
    std::string mwhy;
    if (!metadata.empty() && md.load(metadata, mwhy)) {
        what = "Unity methods";
        Module global;
        const bool by_index = md.methodIndexUsable();
        if (by_index) {
            s32 top = -1;
            for (size_t i = 0; i < md.methodCount(); ++i) top = std::max(top, md.method(i).method_index);
            if (!findGlobalTable(img, static_cast<u32>(top + 1), global)) return;
        }
        std::map<std::string, Module> modules;
        std::map<u64, u32> uses;   // code address -> methods sharing it
        auto moduleOf = [&](const std::string& image) -> const Module& {
            auto it = modules.find(image);
            if (it == modules.end()) {
                Module m;
                findModule(img, image, m);
                for (u32 k = 0; k < m.count; ++k) ++uses[img.rd64(m.pointers + k * 8ull)];
                it = modules.emplace(image, m).first;
            }
            return it->second;
        };
        if (by_index) {
            for (u32 k = 0; k < global.count; ++k) ++uses[img.rd64(global.pointers + k * 8ull)];
        }
        for (size_t i = 0; i < md.methodCount(); ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if ((m.flags & 0x400) || m.declaring_type < 0) continue;   // abstract
            const int score = eventScore(m.name);
            const il2cpp::TypeDef t = md.type(static_cast<size_t>(m.declaring_type));
            const std::string tf = t.full();
            const bool engine = tf.rfind("UnityEngine.", 0) == 0 || tf.rfind("Unity.", 0) == 0 || tf.rfind("System.", 0) == 0;
            const bool spare = (spareWord(t.name) || spareWord(m.name)) && !(m.flags & 0x40) && !engine &&
                               !unsafeToEmpty(m.name);   // not virtual, not called by the engine, returns nothing
            if (spare) {   // room for hook code (codeRegions), when nothing calls it
                u64 at = 0;
                if (by_index) {
                    if (m.method_index >= 0 && static_cast<u32>(m.method_index) < global.count) at = img.rd64(global.pointers + m.method_index * 8ull);
                } else {
                    const Module& mod = moduleOf(md.imageOfType(m.declaring_type));
                    const u32 row = m.token & 0xFFFFFF;
                    if (row && row <= mod.count) at = img.rd64(mod.pointers + (row - 1) * 8ull);
                }
                if (at && uses[at] == 1) names.emplace(at, SpareName{t.full() + "." + m.name, 1});
            }
            if (!score) continue;
            if (libraryScope(t.full()) || libraryScope(m.name)) continue;
            if (eventScore(t.name) == 0 && (contains(lower(t.name), "ui") || t.name.find('<') != std::string::npos)) continue;
            const std::string image = md.imageOfType(m.declaring_type);
            if (image.rfind("Unity", 0) == 0 || image.rfind("System", 0) == 0 || image.rfind("mscorlib", 0) == 0 ||
                image.rfind("Mono", 0) == 0 || image.rfind("DOTween", 0) == 0) continue;   // engine and libraries
            u64 addr = 0;
            if (by_index) {
                if (m.method_index >= 0 && static_cast<u32>(m.method_index) < global.count) addr = img.rd64(global.pointers + m.method_index * 8ull);
            } else {
                const Module& mod = moduleOf(image);
                const u32 row = m.token & 0xFFFFFF;
                if (row && row <= mod.count) addr = img.rd64(mod.pointers + (row - 1) * 8ull);
            }
            if (addr < img.text_off || addr >= text_end || uses[addr] > 1 || !movable(img.rd32(addr))) continue;
            Target tg;
            tg.method = t.full() + "." + m.name;
            tg.address = addr;
            tg.first_instruction = img.rd32(addr);
            scored.push_back({score, tg});
        }
    } else {
        // Unreal: UFUNCTION exec thunks ({name, thunk} pairs whose thunk reads its Stack).
        what = "Unreal functions";
        std::vector<u64> slots;
        for (const auto& x : img.relative) slots.push_back(x.first);
        std::sort(slots.begin(), slots.end());
        for (const auto& x : img.relative) {
            if ((x.first & 7) || x.second < img.ro_off || x.second >= img.ro_off + img.ro_size) continue;
            if (!std::binary_search(slots.begin(), slots.end(), x.first + 8)) continue;
            const u64 code = img.rd64(x.first + 8);
            if (code < img.text_off || code >= text_end) continue;
            const std::string name = cstrAt(img, x.second, 120);
            bool ident = name.size() >= 4;
            for (char ch : name) ident = ident && identChar(ch);
            if (!ident) continue;   // (Unreal functions never give room: Blueprints call them by name)
            const int score = eventScore(name);
            if (!score || !readsX1(img, code) || !movable(img.rd32(code))) continue;
            Target tg;
            tg.method = name;
            tg.address = code;
            tg.first_instruction = img.rd32(code);
            scored.push_back({score, tg});
        }
    }
    if (scored.empty() && metadata.empty()) {
        // C# ports without metadata (MonoGame BRUTE): the runtime's method table names the methods.
        const std::map<u64, std::string> managed = managedMethodNames(img);
        for (const auto& m : managed) {
            if (spareWord(m.second) && !unsafeToEmpty(m.second)) names.emplace(m.first, SpareName{m.second, 0});
        }
        for (const auto& m : managed) {
            const int score = eventScore(m.second);
            if (!score || libraryScope(m.second) || m.first < img.text_off || m.first >= text_end || !movable(img.rd32(m.first))) continue;
            Target tg;
            tg.method = m.second;
            tg.address = m.first;
            tg.first_instruction = img.rd32(m.first);
            scored.push_back({score, tg});
        }
        if (!scored.empty()) what = "C# methods";
    }
    if (scored.empty() && metadata.empty()) {
        // Native games that ship their symbols (C++ ports often export every function): functions whose names
        // sound like events (Mission::Complete, Player::DefeatBoss...), when something calls them.
        what = "native functions";
        std::unordered_set<u64> called;   // bl targets
        for (u64 a = img.text_off; a + 4 <= text_end; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0xFC000000u) == 0x94000000u) called.insert(a + static_cast<u64>(branchOffset(w)));
        }
        for (u64 o = img.dynsym; img.dynsym_size && o + 24 <= img.dynsym + img.dynsym_size; o += 24) {
            const u32 name = img.rd32(o);
            const u8 info = img.mem.size() > o + 4 ? img.mem[o + 4] : 0;
            const u64 value = img.rd64(o + 8);
            if ((info & 0xF) != 2 || value <= img.text_off || value >= text_end || name >= img.dynstr_size) continue;
            NativeName n;
            if (!demangleFirst(cstrAt(img, img.dynstr + name, 512), n)) continue;
            const std::string full = n.scope.empty() ? n.name : n.scope + "::" + n.name;
            if (spareWord(full) && !unsafeToEmpty(n.name)) names.emplace(value, SpareName{full, 0});
            const std::string ls = lower(n.scope);
            if (libraryScope(n.scope) || libraryScope(n.name) || contains(ls, "screen") || contains(ls, "menu") ||
                contains(ls, "hud") || contains(ls, "widget") || contains(ls, "debug")) continue;
            int score = eventScore(n.name);
            if (score && !n.scope.empty() && eventScore(n.scope + "_" + n.name) == 0) score = 0;   // Renderer::Texture::Unlock
            if (score) score += eventScore(n.scope) / 3;   // ChallengeManager::Complete over Swoosh::Complete
            if (!score) continue;
            if (!movable(img.rd32(value)) || !called.count(value)) continue;
            Target tg;
            tg.method = full;
            tg.address = value;
            tg.first_instruction = img.rd32(value);
            scored.push_back({score, tg});
        }
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& sc : scored) {
        if (std::none_of(targets.begin(), targets.end(), [&](const Target& t) { return t.address == sc.second.address; })) {
            targets.push_back(sc.second);
        }
    }
    log.push_back(what + ": " + std::to_string(targets.size()) + " named like events");
}

static bool spareRoom(const Image& img, const std::vector<u8>& metadata, u64 need, u64& lo, u64& hi, u64& dead,
                      std::vector<std::string>& log) {
    std::vector<Target> targets;
    std::string what;
    std::vector<std::string> quiet;
    std::map<u64, SpareName> names;
    recordTargets(img, metadata, targets, what, quiet, names);
    if (names.empty()) return false;
    std::vector<std::string> found;
    const std::vector<Region> regions = codeRegions(img, std::vector<GmFunc>(), need + 0x100000, found, &names);
    size_t best = regions.size();
    for (size_t k = 0; k < regions.size(); ++k) {
        if (regions[k].dead && (best == regions.size() || regions[k].hi - regions[k].lo > regions[best].hi - regions[best].lo)) best = k;
    }
    if (best == regions.size()) return false;
    lo = (regions[best].lo + 15) & ~15ull;
    hi = regions[best].hi;
    dead = regions[best].dead;
    for (const auto& f : found) {
        if (f.find(hexOf(hi - regions[best].dead)) != std::string::npos) {
            log.push_back("hook " + f);
            break;
        }
    }
    return lo < hi;
}

Result makeRecord(const std::string& main_nso, const std::vector<u8>& metadata) {
    Result r;
    r.engine = "record";
    Image img;
    if (!loadImage(main_nso, img, r.why)) return r;
    buildId(img, r);
    const std::vector<GmFunc> table = gmTable(img);
    if (table.empty()) {
        std::vector<Target> targets;
        std::string what;
        std::map<u64, SpareName> names;   // named functions that may give room for hook code (debug ones)
        recordTargets(img, metadata, targets, what, r.log, names);
        r.bits = (img.end + 15) & ~15ull;
        r.counter = r.bits;
        const size_t room = img.mapped > r.bits ? static_cast<size_t>(img.mapped - r.bits) : 0;
        if (targets.size() > room) {
            r.log.push_back("memory after .bss for " + std::to_string(room) + " of " + std::to_string(targets.size()) +
                            " run counters (the most telling names)");
            targets.resize(room);
        }
        if (targets.empty()) {
            r.why = "nothing to record (no " + what + " named like events) or no free memory after .bss";
            return r;
        }
        const std::vector<Region> regions = codeRegions(img, table, targets.size() * 24, r.log, &names);
        size_t fit = 0;
        if (!placeHooks(r, targets, regions, [&](size_t i, u64 cave, u64) {
                return recordCaveCode(cave, r.bits + i, targets[i].first_instruction, targets[i].address + 4);
            }, fit, false)) {
            r.why = "no free space after .text for the hook code";
            return r;
        }
        if (fit < targets.size()) {
            r.log.push_back("code room after .text for " + std::to_string(fit) + " of " + std::to_string(targets.size()) +
                            " (the most telling names)");
        }
        r.record = true;
        r.enum_name = what + " recording";
        r.log.push_back("recording " + std::to_string(r.hooks.size()) + " functions; u8 run counters at main+" + hexOf(r.bits));
        r.ok = true;
        return r;
    }
    // Events that run now and then, most telling first; not Step / Draw (every frame), PreCreate, room codes.
    static const char* const kinds[] = {"_Other_", "_Destroy_", "_CleanUp_", "_Alarm_", "_KeyPress_", "_KeyRelease_",
                                        "_Mouse_", "_Collision_", "_Trigger_", "gml_Script_", "_Create_"};
    std::vector<Target> targets;
    size_t skipped = 0;
    for (const char* kind : kinds) {
        for (const GmFunc& f : table) {
            if (f.name.find(kind) == std::string::npos) continue;
            if (std::string(kind) == "_Create_" && f.name.find("_PreCreate_") != std::string::npos) continue;
            if (std::string(kind) == "gml_Script_" && f.name.rfind("gml_Script_", 0) != 0) continue;
            if (contains(lower(f.name) + "_", "_old_")) continue;   // maybe the code regions
            const u32 first = img.rd32(f.code);
            if (!movable(first)) {
                ++skipped;
                continue;
            }
            bool dup = false;
            for (const Target& t : targets) dup = dup || t.address == f.code;
            if (dup) continue;
            Target t;
            t.method = f.name;
            t.address = f.code;
            t.first_instruction = first;
            targets.push_back(t);
        }
    }
    // Memory: one u8 run counter per hook, after .bss.
    r.bits = (img.end + 15) & ~15ull;
    r.counter = r.bits;
    const size_t room = img.mapped > r.bits ? static_cast<size_t>(img.mapped - r.bits) : 0;
    r.log.push_back("GameMaker: " + std::to_string(table.size()) + " named scripts and events, " +
                    std::to_string(targets.size()) + " to record (" + std::to_string(skipped) +
                    " start with a PC-relative instruction), " + std::to_string(room) + " bytes free after .bss");
    if (targets.size() > room) targets.resize(room);
    if (targets.empty()) {
        r.why = "nothing to record or no free memory after .bss";
        return r;
    }
    const std::vector<Region> regions = codeRegions(img, table, targets.size() * 24, r.log);
    size_t fit = 0;
    if (!placeHooks(r, targets, regions, [&](size_t i, u64 cave, u64) {
            return recordCaveCode(cave, r.bits + i, targets[i].first_instruction, targets[i].address + 4);
        }, fit, false)) {
        r.why = "no free space after .text and no unused old script for the hook code";
        return r;
    }
    if (fit < targets.size()) r.log.push_back("code room for " + std::to_string(fit) + " of " + std::to_string(targets.size()));
    r.record = true;
    r.enum_name = "GameMaker recording";
    r.log.push_back("recording " + std::to_string(r.hooks.size()) + " functions; u8 run counters at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

// GameMaker (YYC) script called with a string: gml_Script_x(self, other, result, argc, args), args[0] an RValue
// {RefString* at +0, kind at +12 (low 24 bits, 1 = string)}, RefString {const char* at +0}. FNV-1a over the bytes.
std::vector<u32> gmStringCaveCode(u64 cave, u64 counter, u64 bits, const std::vector<u32>& table, u32 displaced, u64 back,
                                  u64 report, const GmVmCall* vm) {
    std::vector<u32> c;
    const u32 bits_off = static_cast<u32>(bits - counter);   // 8
    auto at = [&]() { return static_cast<s64>(c.size()); };
    auto imm19 = [](s64 words) { return (static_cast<u32>(words) & 0x7FFFF) << 5; };
    std::vector<s64> to_done;   // branches to patch to "done"
    if (vm) {   // the runner's script entry runs every script: only scripts[index] goes on
        const s64 gpage = static_cast<s64>((vm->got & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
        c.push_back(0x90000000u | ((static_cast<u32>(gpage) & 3) << 29) | (((static_cast<u32>(gpage) >> 2) & 0x7FFFF) << 5) | 9);   // adrp x9, got
        c.push_back(0xF9400000u | (static_cast<u32>((vm->got & 0xFFF) / 8) << 10) | (9 << 5) | 9);   // ldr  x9, [x9, :lo12:got]
        to_done.push_back(at());
        c.push_back(0xB4000000u | 9);                                                    // cbz  x9, done
        c.push_back(0xF9400000u | ((vm->array_off / 8) << 10) | (9 << 5) | 9);          // ldr  x9, [x9, #array_off]
        to_done.push_back(at());
        c.push_back(0xB4000000u | 9);                                                    // cbz  x9, done
        if (vm->index * 8ull <= 32760) {
            c.push_back(0xF9400000u | (vm->index << 10) | (9 << 5) | 9);                // ldr  x9, [x9, #index * 8]
        } else {
            c.push_back(0x52800000u | ((vm->index & 0xFFFF) << 5) | 10);                 // mov  w10, #index
            c.push_back(0xF8605800u | (10 << 16) | (9 << 5) | 9);                        // ldr  x9, [x9, w10, uxtw #3]
        }
        c.push_back(0xEB000000u | (0 << 16) | (9 << 5) | 31);                           // cmp  x9, x0
        to_done.push_back(at());
        c.push_back(0x54000001u);                                                        // b.ne done
    }
    // adrp's page is relative to its own address: after the VM check it isn't the cave's first instruction, and
    // the cave's page may end in between (0.16.10 used the cave's page: a cave near a page end counted elsewhere).
    const s64 page = static_cast<s64>((counter & ~0xFFFull) - ((cave + c.size() * 4) & ~0xFFFull)) >> 12;
    c.push_back(0x90000000u | ((static_cast<u32>(page) & 3) << 29) | (((static_cast<u32>(page) >> 2) & 0x7FFFF) << 5) | 9);   // adrp x9, counter
    c.push_back(0x91000000u | (static_cast<u32>(counter & 0xFFF) << 10) | (9 << 5) | 9);  // add  x9, x9, :lo12:counter
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    to_done.push_back(at());
    c.push_back(0x34000000u | (vm ? 1u : 3u));                                           // cbz  w3 (VM: w1), done (argc)
    c.push_back(vm ? 0xAA0003E0u | (2 << 16) | 11                                        // VM:  mov x11, x2 (&args[0])
                   : 0xF9400000u | (4 << 5) | 11);                                       // YYC: ldr x11, [x4] (args[0])
    to_done.push_back(at());
    c.push_back(0xB4000000u | 11);                                                       // cbz  x11, done
    c.push_back(0xB9400000u | (3 << 10) | (11 << 5) | 10);                               // ldr  w10, [x11, #12] (kind)
    c.push_back(0x12000000u | (23 << 10) | (10 << 5) | 10);                              // and  w10, w10, #0xffffff
    c.push_back(0x71000400u | (10 << 5) | 31);                                           // cmp  w10, #1 (string)
    to_done.push_back(at());
    c.push_back(0x54000001u);                                                            // b.ne done
    c.push_back(0xF9400000u | (11 << 5) | 11);                                           // ldr  x11, [x11] (RefString*)
    to_done.push_back(at());
    c.push_back(0xB4000000u | 11);                                                       // cbz  x11, done
    c.push_back(0xF9400000u | (11 << 5) | 11);                                           // ldr  x11, [x11] (const char*)
    to_done.push_back(at());
    c.push_back(0xB4000000u | 11);                                                       // cbz  x11, done
    c.push_back(0x52800000u | (0x9DC5 << 5) | 12);                                      // mov  w12, #0x9dc5
    c.push_back(0x72A00000u | (0x811C << 5) | 12);                                      // movk w12, #0x811c, lsl #16
    c.push_back(0x52800000u | (0x0193 << 5) | 13);                                      // mov  w13, #0x193
    c.push_back(0x72A00000u | (0x0100 << 5) | 13);                                      // movk w13, #0x100, lsl #16
    const s64 loop = at();
    c.push_back(0x38400400u | (1 << 12) | (11 << 5) | 14);                               // loop: ldrb w14, [x11], #1
    const s64 cbz_end = at();
    c.push_back(0);                                                                      // cbz  w14, hashed
    c.push_back(0x4A000000u | (14 << 16) | (12 << 5) | 12);                              // eor  w12, w12, w14
    c.push_back(0x1B000000u | (13 << 16) | (31 << 10) | (12 << 5) | 12);                 // mul  w12, w12, w13
    c.push_back(0x14000000u | (static_cast<u32>(loop - at()) & 0x3FFFFFFu));             // b    loop
    const s64 hashed = at();
    c[static_cast<size_t>(cbz_end)] = 0x34000000u | imm19(hashed - cbz_end) | 14;
    if (bits_off >= 8) c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 12);            // str  w12, [x9, #4]
    const s64 adr = at();
    c.push_back(0);                                                                      // adr  x11, table
    c.push_back(0x52800000u | 10);                                                       // mov  w10, #0
    const s64 find = at();
    c.push_back(0x71000000u | (static_cast<u32>(table.size()) << 10) | (10 << 5) | 31);  // find: cmp w10, #N
    to_done.push_back(at());
    c.push_back(0x54000002u);                                                            // b.hs done
    c.push_back(0xB8605800u | (10 << 16) | (11 << 5) | 14);                              // ldr  w14, [x11, w10, uxtw #2]
    c.push_back(0x6B000000u | (12 << 16) | (14 << 5) | 31);                              // cmp  w14, w12
    c.push_back(0x54000000u | imm19(3));                                                 // b.eq found
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(find - at()) & 0x3FFFFFFu));             // b    find
    c.push_back(0x53037C00u | (10 << 5) | 13);                                           // found: lsr w13, w10, #3
    c.push_back(0x8B000000u | (13 << 16) | (9 << 5) | 9);                                // add  x9, x9, x13
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 14);                         // ldrb w14, [x9, #8]
    c.push_back(0x12000800u | (10 << 5) | 15);                                           // and  w15, w10, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (15 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w15
    if (report) c.push_back(tstMask(14));                                                // tst  w14, w13
    c.push_back(0x2A000000u | (13 << 16) | (14 << 5) | 14);                              // orr  w14, w14, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 14);                         // strb w14, [x9, #8]
    appendReport(c, cave, report, bits_off);
    const s64 done = at();
    for (s64 b : to_done) c[static_cast<size_t>(b)] |= imm19(done - b);
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    if (c.size() % 2) c.push_back(0xD503201Fu);                                          // nop: table 8-aligned
    const s64 table_at = at();
    const s64 off = (table_at - adr) * 4;
    c[static_cast<size_t>(adr)] = 0x10000000u | ((static_cast<u32>(off) & 3) << 29) | (((static_cast<u32>(off) >> 2) & 0x7FFFF) << 5) | 11;
    for (u32 h : table) c.push_back(h);
    return c;
}

u32 bytesHash(const std::string& s) {
    u32 h = 0x811C9DC5u;
    for (unsigned char ch : s) h = (h ^ ch) * 0x01000193u;
    return h;
}

namespace {

bool adrpAt(const Image& img, u64 a, u32& reg, u64& page) {
    const u32 w = img.rd32(a);
    if ((w & 0x9F000000u) != 0x90000000u) return false;
    reg = w & 31;
    s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
    if (imm & (1 << 20)) imm -= 1 << 21;
    page = static_cast<u64>(static_cast<s64>(a & ~0xFFFull) + (imm << 12));
    return true;
}

// YoYo's Script_Data(index): a short leaf ending "adrp xB; ldr xB, [xB, :got:]; ldr xA, [xB, #off];
// ldr x0, [xA, wI, sxtw #3]; ret" (after a bounds check; uxtw when the compiler knows the index isn't negative). Gives the GOT slot and the array's offset.
bool scriptDataShape(const Image& img, u64 f, u64& got, u32& array_off) {
    for (u64 a = f + 12; a < f + 4 * 24; a += 4) {
        const u32 w = img.rd32(a);
        if (w == 0xD65F03C0u) return false;   // ret before the load
        if ((w & 0xFFE07C1Fu) != 0xF8605800u) continue;   // ldr x0, [xN, wM, sxtw / uxtw #3]
        const u32 n = (w >> 5) & 31;
        const u32 p = img.rd32(a - 4), q = img.rd32(a - 8);
        if ((p & 0xFFC00000u) != 0xF9400000u || (p & 31) != n) return false;   // ldr xN, [xB, #off]
        const u32 b = (p >> 5) & 31;
        if ((q & 0xFFC00000u) != 0xF9400000u || (q & 31) != b || ((q >> 5) & 31) != b) return false;   // ldr xB, [xB, #lo]
        u32 reg = 0;
        u64 page = 0;
        if (!adrpAt(img, a - 12, reg, page) || reg != b) return false;
        if (img.rd32(a + 4) != 0xD65F03C0u) return false;
        got = page + ((q >> 10) & 0xFFF) * 8;
        array_off = ((p >> 10) & 0xFFF) * 8;
        return got >= img.data_off && got + 8 <= img.end;
    }
    return false;
}

bool gmVmRunnerIn(const Image& img, GmVmRunner& out, std::string& why) {
    static const char kDoCall[] = "DoCall :: Execution Engine type error";
    u64 str = 0;
    for (u64 a = img.ro_off; a + sizeof(kDoCall) <= img.ro_off + img.ro_size; ++a) {
        if (img.mem[a] == 'D' && std::memcmp(&img.mem[a], kDoCall, sizeof(kDoCall)) == 0) {
            str = a;
            break;
        }
    }
    if (!str) {
        why = "no YoYo VM interpreter in main (no DoCall message)";
        return false;
    }
    const u64 text_end = img.text_off + img.text_size;
    std::vector<u64> refs;   // adrp + add of the message
    for (u64 a = img.text_off; a + 8 <= text_end; a += 4) {
        u32 reg = 0;
        u64 page = 0;
        if (!adrpAt(img, a, reg, page) || page != (str & ~0xFFFull)) continue;
        for (u64 b = a + 4; b < a + 32 && b < text_end; b += 4) {
            const u32 w = img.rd32(b);
            if ((w & 0xFF800000u) == 0x91000000u && ((w >> 5) & 31) == reg && ((w >> 10) & 0xFFF) == (str & 0xFFF)) {
                refs.push_back(a);
                break;
            }
        }
    }
    // Near DoCall's message: bl Script_Data, then (no other call) a tail call b T: the script entry.
    std::vector<u64> entries;
    for (u64 r : refs) {
        const u64 lo = r > img.text_off + 0x1000 ? r - 0x1000 : img.text_off, hi = std::min(text_end, r + 0x1000);
        for (u64 a = lo; a + 4 <= hi; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0xFC000000u) != 0x94000000u) continue;
            const u64 f = a + static_cast<u64>(branchOffset(w));
            u64 got = 0;
            u32 off = 0;
            if (f >= text_end || !scriptDataShape(img, f, got, off)) continue;
            for (u64 b = a + 4; b < a + 4 * 24 && b < hi; b += 4) {
                const u32 x = img.rd32(b);
                if ((x & 0xFC000000u) == 0x94000000u || x == 0xD65F03C0u) break;   // another call, or a return
                if ((x & 0xFC000000u) != 0x14000000u) continue;
                const u64 t = b + static_cast<u64>(branchOffset(x));
                if (t >= img.text_off && t < text_end) {
                    if (std::find(entries.begin(), entries.end(), t) == entries.end()) entries.push_back(t);
                    out.script_data = f;
                    out.got = got;
                    out.array_off = off;
                }
                break;
            }
        }
    }
    if (entries.size() != 1) {
        why = entries.empty() ? "no script call path found in the VM interpreter (Script_Data then a tail call)"
                              : std::to_string(entries.size()) + " possible script entries in the VM interpreter: not hooked";
        return false;
    }
    out.entry = entries[0];
    return true;
}

Result makeGameMakerVM(const Image& img, Result r, const std::vector<std::string>& string_ids, const gmvm::Script& vm) {
    GmVmRunner run;
    std::string why;
    if (!gmVmRunnerIn(img, run, why)) {
        r.why = why;
        return r;
    }
    r.log.push_back("VM runner: Script_Data at main+" + hexOf(run.script_data) + " (scripts through the GOT slot main+" +
                    hexOf(run.got) + ", array at +" + std::to_string(run.array_off) + "), script entry at main+" +
                    hexOf(run.entry));
    if (!movable(img.rd32(run.entry))) {
        r.why = "the VM's script entry starts with a PC-relative instruction";
        return r;
    }
    std::vector<std::string> ids;
    // The game's own trophy table (vm.order) lists every name the script can get: with it, strings found elsewhere in
    // the game (gml_Script_trophy_init, trophy_install_dot...) would only be unnamed rows in the list.
    const std::vector<std::string> none;
    for (const auto& v : {vm.ids, vm.order, vm.order.empty() ? string_ids : none}) {
        for (const auto& s : v) {
            if (!s.empty() && s.size() < 256 && std::find(ids.begin(), ids.end(), s) == ids.end()) ids.push_back(s);
        }
    }
    if (ids.size() > 4000) ids.resize(4000);
    const RamPlan ram = planRam(img.end, img.mapped, true, ids.size());
    r.counter = ram.counter;
    r.bits = ram.bits;
    if (!ram.note.empty()) r.log.push_back(ram.note);
    if (ram.room_bits < ids.size() && ram.room_bits > 0) {
        r.log.push_back("only " + std::to_string(ram.room_bits) + " of " + std::to_string(ids.size()) +
                        " names fit in the free memory after .bss");
        ids.resize(static_cast<size_t>(ram.room_bits));
    }
    if (!ramCheck(r, img.mapped, ids.size(), true)) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    std::vector<u32> hashes;
    for (const auto& s : ids) hashes.push_back(bytesHash(s));
    Target t;
    t.method = "gml_Script_" + vm.name + "(name) via the VM's script entry";
    t.address = run.entry;
    t.first_instruction = img.rd32(run.entry);
    t.arg_register = 2;
    std::vector<Target> targets{t};
    GmVmCall call;
    call.got = run.got;
    call.array_off = run.array_off;
    call.index = static_cast<u32>(vm.index);
    const std::vector<Region> regions = codeRegions(img, std::vector<GmFunc>(), 64 * 4 + hashes.size() * 4 + 64, r.log);
    size_t fit = 0;
    placeHooks(r, targets, regions, [&](size_t, u64 cave, u64 report) {
        return gmStringCaveCode(cave, r.counter, r.bits, hashes, t.first_instruction, t.address + 4, report, &call);
    }, fit);
    if (!fit) {
        r.why = "no free space after .text for the hook code";
        return r;
    }
    r.by_name = true;
    r.enum_name = "names (GameMaker string)";
    for (size_t i = 0; i < ids.size(); ++i) r.achievements.push_back(Achievement{ids[i], static_cast<s64>(i), "", "", false});
    r.log.push_back("hooked " + vm.name + " (script " + std::to_string(vm.index) + ", bytecode " +
                    std::to_string(vm.bytecode) + ") by name: " + std::to_string(ids.size()) + " names from " +
                    std::to_string(vm.calls) + " call site(s) in game.win; counter at main+" + hexOf(r.counter) +
                    ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

} // namespace

bool gmVmRunner(const std::string& main_nso, GmVmRunner& out, std::string& why) {
    Image img;
    return loadImage(main_nso, img, why) && gmVmRunnerIn(img, out, why);
}

// A GameMaker game's own achievement script (Katana ZERO 1.0.5: trigger_steam_achievement("ACH_CAT"), an empty
// stub on Switch): hooked by name, like Unity's. Without one, the recording hook.
Result makeGameMaker(const std::string& main_nso, const std::vector<std::string>& string_ids,
                     const gmvm::Script* vm) {
    Result r;
    r.engine = "gamemaker";
    Image img;
    if (!loadImage(main_nso, img, r.why)) return r;
    buildId(img, r);
    const std::vector<GmFunc> table = gmTable(img);
    if (table.empty()) {
        if (vm) {
            for (const auto& l : vm->log) r.log.push_back("game.win: " + l);
            if (vm->found()) return makeGameMakerVM(img, r, string_ids, *vm);
            r.why = "bytecode game (YoYo VM runner): " + (vm->why.empty() ? std::string("game.win's scripts weren't read") : vm->why);
            return r;
        }
        r.why = "no GameMaker function table in main (not a YYC game; bytecode games need game.win's scripts)";
        return r;
    }
    const GmFunc* script = nullptr;
    for (const GmFunc& f : table) {
        const std::string l = lower(f.name);
        if (l.rfind("gml_script_", 0) != 0 || (!analyzer::achievementWord(l))) continue;
        if (!gmvm::unlockScriptName(l)) {
            r.log.push_back("  left out " + f.name);
            continue;
        }
        if (!movable(img.rd32(f.code))) {
            r.log.push_back("  " + f.name + ": starts with a PC-relative instruction");
            continue;
        }
        r.log.push_back("candidate " + f.name + " at main+" + hexOf(f.code));
        if (!script) script = &f;
    }
    if (!script) {
        r.log.push_back("no achievement script: recording instead");
        Result rec = makeRecord(main_nso);
        rec.log.insert(rec.log.begin(), r.log.begin(), r.log.end());
        return rec;
    }
    std::vector<std::string> ids;
    for (const auto& s : string_ids) {
        if (!s.empty() && s.size() < 256 && std::find(ids.begin(), ids.end(), s) == ids.end()) ids.push_back(s);
    }
    if (ids.empty()) {
        r.why = "the game unlocks by name (" + script->name + "), but no names are known: add its PC list (tools/fetch_steam.py)";
        return r;
    }
    if (ids.size() > 4000) ids.resize(4000);
    const RamPlan ram = planRam(img.end, img.mapped, true, ids.size());
    r.counter = ram.counter;
    r.bits = ram.bits;
    if (!ram.note.empty()) r.log.push_back(ram.note);
    if (ram.room_bits < ids.size() && ram.room_bits > 0) {
        r.log.push_back("only " + std::to_string(ram.room_bits) + " of " + std::to_string(ids.size()) +
                        " names fit in the free memory after .bss (the PC list's first)");
        ids.resize(static_cast<size_t>(ram.room_bits));
    }
    if (!ramCheck(r, img.mapped, ids.size(), true)) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    std::vector<u32> hashes;
    for (const auto& s : ids) hashes.push_back(bytesHash(s));
    Target t;
    t.method = script->name + "(name)";
    t.address = script->code;
    t.first_instruction = img.rd32(script->code);
    t.arg_register = 4;
    std::vector<Target> targets{t};
    const std::vector<Region> regions = codeRegions(img, table, 64 * 4 + hashes.size() * 4, r.log);
    size_t fit = 0;
    placeHooks(r, targets, regions, [&](size_t, u64 cave, u64 report) {
        return gmStringCaveCode(cave, r.counter, r.bits, hashes, t.first_instruction, t.address + 4, report);
    }, fit);
    if (!fit) {
        r.why = "no free space after .text and no unused old script for the hook code";
        return r;
    }
    r.by_name = true;
    r.enum_name = "names (GameMaker string)";
    for (size_t i = 0; i < ids.size(); ++i) r.achievements.push_back(Achievement{ids[i], static_cast<s64>(i), "", "", false});
    r.log.push_back("hooked " + script->name + " by name: " + std::to_string(ids.size()) + " names; counter at main+" +
                    hexOf(r.counter) + ", last name's hash at main+" + hexOf(r.counter + 4) + ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

// Any engine: a C string (or UTF-16, wide) in x<a>; FNV-1a over its bytes (units), as bytesHash (stringHash) give.
std::vector<u32> cstrCaveCode(u64 cave, u64 counter, u64 bits, u32 a, bool wide, const std::vector<u32>& table,
                              u32 displaced, u64 back, u64 report) {
    std::vector<u32> c;
    const s64 page = static_cast<s64>((counter & ~0xFFFull) - (cave & ~0xFFFull)) >> 12;
    const u32 immlo = static_cast<u32>(page) & 3, immhi = (static_cast<u32>(page) >> 2) & 0x7FFFF;
    const u32 bits_off = static_cast<u32>(bits - counter);   // 8
    auto at = [&]() { return static_cast<s64>(c.size()); };
    auto imm19 = [](s64 words) { return (static_cast<u32>(words) & 0x7FFFF) << 5; };
    std::vector<s64> to_done;
    c.push_back(0x90000000u | (immlo << 29) | (immhi << 5) | 9);                          // adrp x9, counter
    c.push_back(0x91000000u | (static_cast<u32>(counter & 0xFFF) << 10) | (9 << 5) | 9);  // add  x9, x9, :lo12:counter
    c.push_back(0xB9400000u | (9 << 5) | 10);                                            // ldr  w10, [x9]
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0xB9000000u | (9 << 5) | 10);                                            // str  w10, [x9]
    c.push_back(0xAA0003E0u | (a << 16) | 11);                                           // mov  x11, xA
    to_done.push_back(at());
    c.push_back(0xB4000000u | 11);                                                       // cbz  x11, done
    c.push_back(0x52800000u | (0x9DC5 << 5) | 12);                                      // mov  w12, #0x9dc5
    c.push_back(0x72A00000u | (0x811C << 5) | 12);                                      // movk w12, #0x811c, lsl #16
    c.push_back(0x52800000u | (0x0193 << 5) | 13);                                      // mov  w13, #0x193
    c.push_back(0x72A00000u | (0x0100 << 5) | 13);                                      // movk w13, #0x100, lsl #16
    const s64 loop = at();
    c.push_back(wide ? 0x78400400u | (2 << 12) | (11 << 5) | 14                         // loop: ldrh w14, [x11], #2
                     : 0x38400400u | (1 << 12) | (11 << 5) | 14);                        //    or ldrb w14, [x11], #1
    const s64 cbz_end = at();
    c.push_back(0);                                                                      // cbz  w14, hashed
    c.push_back(0x4A000000u | (14 << 16) | (12 << 5) | 12);                              // eor  w12, w12, w14
    c.push_back(0x1B000000u | (13 << 16) | (31 << 10) | (12 << 5) | 12);                 // mul  w12, w12, w13
    c.push_back(0x14000000u | (static_cast<u32>(loop - at()) & 0x3FFFFFFu));             // b    loop
    const s64 hashed = at();
    c[static_cast<size_t>(cbz_end)] = 0x34000000u | imm19(hashed - cbz_end) | 14;
    if (bits_off >= 8) c.push_back(0xB9000000u | (1 << 10) | (9 << 5) | 12);            // str  w12, [x9, #4]
    const s64 adr = at();
    c.push_back(0);                                                                      // adr  x11, table
    c.push_back(0x52800000u | 10);                                                       // mov  w10, #0
    const s64 find = at();
    c.push_back(0x71000000u | (static_cast<u32>(table.size()) << 10) | (10 << 5) | 31);  // find: cmp w10, #N
    to_done.push_back(at());
    c.push_back(0x54000002u);                                                            // b.hs done
    c.push_back(0xB8605800u | (10 << 16) | (11 << 5) | 14);                              // ldr  w14, [x11, w10, uxtw #2]
    c.push_back(0x6B000000u | (12 << 16) | (14 << 5) | 31);                              // cmp  w14, w12
    c.push_back(0x54000000u | imm19(3));                                                 // b.eq found
    c.push_back(0x11000400u | (10 << 5) | 10);                                           // add  w10, w10, #1
    c.push_back(0x14000000u | (static_cast<u32>(find - at()) & 0x3FFFFFFu));             // b    find
    c.push_back(0x53037C00u | (10 << 5) | 13);                                           // found: lsr w13, w10, #3
    c.push_back(0x8B000000u | (13 << 16) | (9 << 5) | 9);                                // add  x9, x9, x13
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 14);                         // ldrb w14, [x9, #8]
    c.push_back(0x12000800u | (10 << 5) | 15);                                           // and  w15, w10, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (15 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w15
    if (report) c.push_back(tstMask(14));                                                // tst  w14, w13
    c.push_back(0x2A000000u | (13 << 16) | (14 << 5) | 14);                              // orr  w14, w14, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 14);                         // strb w14, [x9, #8]
    appendReport(c, cave, report, bits_off);
    const s64 done = at();
    for (s64 b : to_done) c[static_cast<size_t>(b)] |= imm19(done - b);
    appendMoved(c, cave, displaced, back - 4, back);                                 // the moved instruction, b back
    if (c.size() % 2) c.push_back(0xD503201Fu);                                          // nop: table 8-aligned
    const s64 off = (at() - adr) * 4;
    c[static_cast<size_t>(adr)] = 0x10000000u | ((static_cast<u32>(off) & 3) << 29) | (((static_cast<u32>(off) >> 2) & 0x7FFFF) << 5) | 11;
    for (u32 h : table) c.push_back(h);
    return c;
}

// The first parameter of an Itanium-mangled function: _ZN[K]<len><id>...E<param> or _Z<len><id><param>.
bool demangleFirst(const std::string& m, NativeName& out) {
    out = NativeName();
    if (m.compare(0, 2, "_Z") != 0) return false;
    size_t p = 2;
    std::vector<std::string> parts;
    auto ident = [&]() {
        size_t n = 0;
        while (p < m.size() && m[p] >= '0' && m[p] <= '9') n = n * 10 + static_cast<size_t>(m[p++] - '0');
        if (n == 0 || p + n > m.size()) return false;
        parts.push_back(m.substr(p, n));
        p += n;
        return true;
    };
    if (p < m.size() && m[p] == 'N') {
        out.nested = true;
        ++p;
        while (p < m.size() && (m[p] == 'K' || m[p] == 'V' || m[p] == 'r' || m[p] == 'R' || m[p] == 'O')) ++p;
        while (p < m.size() && m[p] != 'E') {
            if (!ident()) return false;   // templates, substitutions, constructors: not handled
        }
        if (p >= m.size()) return false;
        ++p;
    } else if (!ident()) {
        return false;
    }
    if (parts.empty()) return false;
    out.name = parts.back();
    for (size_t i = 0; i + 1 < parts.size(); ++i) out.scope += (i ? "::" : "") + parts[i];
    const std::string rest = m.substr(p);
    if (rest.empty() || rest[0] == 'v') out.kind = 0;
    else if (std::string("cahstijlmxy").find(rest[0]) != std::string::npos) out.kind = 'i';
    else if (rest[0] == 'N' || (rest[0] >= '1' && rest[0] <= '9')) out.kind = 'e';   // a named type by value: an enum
    else if (rest.compare(0, 3, "PKc") == 0 || rest.compare(0, 2, "Pc") == 0) out.kind = 's';
    else if (rest.compare(0, 4, "PKDs") == 0 || rest.compare(0, 3, "PDs") == 0) out.kind = 'w';
    return true;
}

namespace {

struct Xrefs {
    std::vector<std::pair<u64, u64>> calls;   // (target, site) of every bl / b, sorted
    std::vector<u64> pointers;                // relocated pointers' targets, sorted
    explicit Xrefs(const Image& img) {
        for (u64 a = img.text_off; a + 4 <= img.text_off + img.text_size; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0x7C000000u) == 0x14000000u) calls.emplace_back(a + static_cast<u64>(branchOffset(w)), a);
        }
        std::sort(calls.begin(), calls.end());
        for (const auto& x : img.relative) pointers.push_back(x.second);
        std::sort(pointers.begin(), pointers.end());
    }
    std::vector<u64> sites(u64 f) const {
        std::vector<u64> out;
        for (auto it = std::lower_bound(calls.begin(), calls.end(), std::pair<u64, u64>(f, 0)); it != calls.end() && it->first == f; ++it)
            out.push_back(it->second);
        return out;
    }
    size_t pointed(u64 f) const {
        return static_cast<size_t>(std::upper_bound(pointers.begin(), pointers.end(), f) - std::lower_bound(pointers.begin(), pointers.end(), f));
    }
};

// Which of w0..w3 the callers set just before calling (mov wN, #imm, or adrp + add for a string): the parameter's
// register, and the largest constant passed.
u32 voteRegister(const Image& img, const std::vector<u64>& sites, bool string, u32 fallback, s64& max_value) {
    size_t votes[4] = {};
    max_value = -1;
    for (u64 s : sites) {
        for (u64 a = s >= 24 ? s - 24 : 0; a < s; a += 4) {
            const u32 w = img.rd32(a);
            const u32 d = w & 31;
            if (d > 3) continue;
            if (!string && ((w & 0x7F800000u) == 0x52800000u)) {   // movz wN / xN, #imm
                ++votes[d];
                max_value = std::max<s64>(max_value, (w >> 5) & 0xFFFF);
            } else if (string && (w & 0xFF800000u) == 0x91000000u && (img.rd32(a - 4) & 0x9F00001Fu) == (0x90000000u | ((w >> 5) & 31))) {
                ++votes[d];   // adrp xK + add xN, xK, #lo12
            }
        }
    }
    u32 best = fallback;
    for (u32 k = 0; k < 4; ++k) {
        if (votes[k] > votes[best]) best = k;
    }
    return best;
}

std::string idOf(const std::string& s) {   // a printable identifier, as achievement ids are
    if (s.size() < 3 || s.size() > 128) return std::string();
    for (char ch : s) {
        if (ch <= ' ' || ch > '~') return std::string();
    }
    return s;
}

} // namespace

// Any engine (C++ with its symbols, or ids passed as strings): see hook.h.
// MonoGame "BRUTE" C# ports keep a method table for reflection: {L"Name", ..., invoke stub}; the stub's first
// call is the method itself. Returns method address -> name (identifier names only).
static std::map<u64, std::string> managedMethodNames(const Image& img) {
    std::map<u64, std::string> out;
    const u64 text_end = img.text_off + img.text_size;
    auto page = [](u64 at, u32 w) {
        s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
        if (imm & (1 << 20)) imm -= 1 << 21;
        return (at & ~0xFFFull) + static_cast<u64>(imm << 12);
    };
    for (u64 a = img.text_off; a + 8 <= text_end; a += 4) {
        const u32 w = img.rd32(a), x = img.rd32(a + 4);
        if ((w & 0x9F000000u) != 0x90000000u || (x & 0xFFC00000u) != 0x91000000u || ((x >> 5) & 31) != (w & 31)) continue;
        const u64 at = page(a, w) + ((x >> 10) & 0xFFF);
        if (at < img.ro_off || at + 2 > img.ro_off + img.ro_size || (at & 1) || img.mem[at + 1] != 0) continue;
        std::string t;
        for (u64 b = at; b + 1 < img.ro_off + img.ro_size && t.size() < 66 && img.mem[b] && img.mem[b + 1] == 0; b += 2) {
            t += static_cast<char>(img.mem[b]);
        }
        if (t.size() < 3 || t.size() > 64 || !((t[0] >= 'A' && t[0] <= 'Z') || (t[0] >= 'a' && t[0] <= 'z'))) continue;
        bool ident = true;
        for (char ch : t) ident = ident && identChar(ch);
        if (!ident) continue;
        for (u64 c = a + 8; c < a + 64 && c + 8 <= text_end; c += 4) {   // the stub's address, stored next
            const u32 y = img.rd32(c), z = img.rd32(c + 4);
            if ((y & 0x9F000000u) != 0x90000000u || (z & 0xFFC00000u) != 0x91000000u || ((z >> 5) & 31) != (y & 31)) continue;
            const u64 stub = page(c, y) + ((z >> 10) & 0xFFF);
            if (stub < img.text_off || stub >= text_end) break;
            for (u64 d = stub; d < stub + 32 && d + 4 <= text_end; d += 4) {
                const u32 v = img.rd32(d);
                if ((v & 0xFC000000u) == 0x94000000u) {
                    out.emplace(d + static_cast<u64>(branchOffset(v)), t);
                    break;
                }
                if (v == 0xD65F03C0u) break;
            }
            break;
        }
    }
    return out;
}

// A name that asks rather than does: IsAchievementUnlocked, HasTrophy, GetAchievement...
bool queryName(const std::string& name) {
    const std::string l = lower(name);
    for (const char* p : {"is", "has", "get", "can", "check", "show", "display", "draw", "render", "load", "save", "reset",
                          "clear", "lock", "should", "was", "did", "count", "find"}) {
        const size_t n = std::strlen(p);
        // a whole first word: isUnlocked, Is_Unlocked, IsAchievement (not "island", "showdown")
        if (name.size() > n && l.compare(0, n, p) == 0 && !(name[n] >= 'a' && name[n] <= 'z')) return true;
    }
    return contains(l, "isunlocked") || contains(l, "isachiev") || contains(l, "unlocked");
}

// Sony NP Trophy ports (PS3 / Vita / PS4 / PS5 code built for Switch, usually stripped): see sonyTrophy below.
namespace {

u64 sPage(u64 at, u32 w) {   // adrp's page
    s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
    if (imm & (1 << 20)) imm -= 1 << 21;
    return (at & ~0xFFFull) + static_cast<u64>(imm << 12);
}
bool sBl(u32 w) { return (w & 0xFC000000u) == 0x94000000u; }
bool sB(u32 w) { return (w & 0xFC000000u) == 0x14000000u; }
bool sRet(u32 w) { return (w & 0xFFFFFC1Fu) == 0xD65F0000u; }
bool sBr(u32 w) { return (w & 0xFE1F0000u) == 0xD61F0000u; }   // br / blr / ret
bool sStack(u32 base) { return base == 31 || base == 29; }

// Whether an instruction writes general register `reg` (data processing and loads; stores and branches don't,
// bl writes x30). Approximate: SIMD loads count as writing their register number.
bool sWrites(u32 w, u32 reg) {
    if ((w & 0x3B000000u) == 0x18000000u) return (w & 31) == reg;                     // ldr (literal)
    if ((w & 0x0A000000u) == 0x08000000u) {                                          // loads and stores
        if ((w & 0x3A000000u) == 0x28000000u) return ((w >> 22) & 1) && ((w & 31) == reg || ((w >> 10) & 31) == reg);
        return ((w >> 22) & 3) != 0 && (w & 31) == reg;                             // opc 00: a store
    }
    if ((w & 0x1C000000u) == 0x14000000u) return sBl(w) && reg == 30;                // branches, system
    return (w & 31) == reg;
}

bool sTestsW0(u32 y) {   // cbz / cbnz / tbz / tbnz / cmp on w0 or x0
    return (y & 0x7E00001Fu) == 0x34000000u || (y & 0x7E00001Fu) == 0x36000000u || (y & 0x7F0003FFu) == 0x7100001Fu ||
           ((y & 0x7F2003FFu) == 0x6B00001Fu);
}

// "troph" starting a word: trophy.c, psn_trophy, netTrophy (camelCase), TROPHY_TASK; not atrophy, apostrophe,
// catastrophe (a lowercase letter before it).
bool trophyWordAt(const std::string& s) {
    const std::string l = lower(s);
    for (size_t p = l.find("troph"); p != std::string::npos; p = l.find("troph", p + 1)) {
        if (p == 0) return true;
        const char c = s[p - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return true;
        if (c >= 'a' && c <= 'z' && s[p] == 'T') return true;
    }
    return false;
}

// A source file path (__FILE__ in asserts, allocators, logs) with a component named for trophies.
bool trophySourcePath(const std::string& s) {
    if (s.size() < 5 || s.size() > 260) return false;
    const size_t slash = s.find_last_of("/\\"), dot = s.rfind('.');
    if (slash == std::string::npos || dot == std::string::npos || dot < slash) return false;
    const std::string ext = lower(s.substr(dot + 1));
    if (ext != "c" && ext != "cc" && ext != "cpp" && ext != "cxx" && ext != "h" && ext != "hpp") return false;
    for (size_t from = 0; from <= dot;) {
        size_t to = s.find_first_of("/\\", from);
        if (to == std::string::npos || to > dot) to = dot;
        if (to > from && trophyWordAt(s.substr(from, to - from))) return true;
        from = to + 1;
    }
    return false;
}

// The Sony NP Trophy API a string names (sceNpTrophyUnlockTrophy, sceNpTrophy2Init...), whole word, else "".
std::string sonyApi(const std::string& s) {
    const size_t p = lower(s).find("scenptrophy");
    if (p == std::string::npos || (p > 0 && identChar(s[p - 1]))) return std::string();
    size_t e = p;
    while (e < s.size() && identChar(s[e])) ++e;
    return s.substr(p, e - p);
}

// 'u' unlocks (sceNpTrophyUnlockTrophy, sceNpTrophy2UnlockTrophy), 'q' asks (Get / Is / Has / Check / Query...),
// 's' sets up or tears down (Init, Create/Register/Destroy Context or Handle, Term, Abort...).
char sonyApiRole(const std::string& api) {
    std::string rest = lower(api.substr(std::min<size_t>(11, api.size())));
    if (!rest.empty() && rest[0] == '2') rest.erase(0, 1);
    if (rest.rfind("unlock", 0) == 0) return 'u';
    for (const char* q : {"get", "is", "has", "check", "query", "show"}) {
        if (rest.rfind(q, 0) == 0) return 'q';
    }
    return 's';
}

struct SonyPick {
    Target t;
    int rank = 0;
    s64 lo = -1, hi = -1;   // trophy ids the callers pass (constants, a range check); -1: not seen
    std::string how;        // where the ids were seen
};

} // namespace

// Ports from PS3 / Vita / PS4 / PS5 keep their trophy module (a queue, a state machine, an "UNLOCK" thread) over
// Switch stubs of Sony's NP Trophy API: sceNpTrophyUnlockTrophy(ctx x0, handle x1, trophy id w2, int* platinum x3).
// Stripped builds have no symbols; what survives is the API's names in the stubs' log lines, the module's source
// path (__FILE__ in its allocations and asserts) and its thread names. From those seeds:
//  - a named unlock stub that live code calls with an id in w2 (rank 3);
//  - in the module (functions naming the source path or calling the API stubs, and the thread / task entries they
//    pass as code pointers): an unnamed call (ctx, handle, w2, &out) to a stub that returns 0, with `out` a stack
//    slot set to -1 (by the caller or the stub): the unlock stub whose log line was stripped (rank 2);
//  - the main thread's entry into the module: a function the game calls that stores its integer argument in a
//    heap node whose field the module reads back (the unlock queue). It runs even when the worker thread or task is
//    missing, so it is preferred (rank 4).
// API names that ask (Get/Is/Has...) or set up (Init/Create/Register/Destroy...) only locate the module.
static std::vector<SonyPick> sonyTrophy(const Image& img, const Xrefs& xr, Result& r,
                                        const std::function<bool(u64, const std::string&)>& usable) {
    std::vector<SonyPick> out;
    const u64 text_end = img.text_off + img.text_size, ro_end = img.ro_off + img.ro_size;
    struct Seed {
        u64 at;
        std::string text, api;
        char kind;   // 'a' API name, 'p' source path, 's' supporting (thread / proc names): never enough alone
        size_t refs = 0;
    };
    std::vector<Seed> seeds;
    std::unordered_map<u64, size_t> seed_at;
    for (u64 a = img.ro_off; a < ro_end; ++a) {
        if ((a > img.ro_off && img.mem[a - 1] != 0) || !img.mem[a]) continue;
        size_t n = 0;
        while (a + n < ro_end && n < 300 && img.mem[a + n]) ++n;
        const u64 next = a + n;
        if (n < 6 || n >= 300) {
            a = next;
            continue;
        }
        const std::string s(reinterpret_cast<const char*>(&img.mem[a]), n);
        bool printable = true, ident = true;
        for (char ch : s) {
            printable = printable && ch >= ' ' && ch <= '~';
            ident = ident && identChar(ch);
        }
        const std::string l = printable ? lower(s) : std::string();
        Seed sd{a, s, std::string(), 0};
        if (!printable) {
        } else if (!(sd.api = sonyApi(s)).empty()) {
            sd.kind = 'a';
        } else if (trophySourcePath(s)) {
            sd.kind = 'p';
        } else if ((contains(l, "unlock") && contains(l, "thread")) ||
                   (ident && trophyWordAt(s) &&
                    (contains(l, "proc") || contains(l, "thread") || contains(l, "task") || contains(l, "worker") || contains(l, "queue")))) {
            sd.kind = 's';
        }
        if (sd.kind) {
            seed_at[a] = seeds.size();
            seeds.push_back(sd);
        }
        a = next;
    }
    if (!std::any_of(seeds.begin(), seeds.end(), [](const Seed& s) { return s.kind != 's'; })) return out;

    // Code index, only for games with seeds: function starts (bl targets, pointers, code addresses made by adrp + add,
    // after padding or with a frame right after a return), code pointers, and the seeds' references (adrp + add up
    // to 7 instructions apart, adr, or a pointer slot loaded by adrp + ldr).
    std::vector<u64> starts, weak;   // weak: a frame right after a return, maybe the same function's slow path
    std::multimap<u64, u64> code_ptr;              // code address -> where it is made
    std::vector<std::pair<size_t, u64>> seed_refs;   // (seed, site)
    std::unordered_map<u64, size_t> slot_seed;       // pointer slot -> seed
    std::unordered_map<u64, u64> rel(img.relative.begin(), img.relative.end());
    for (const auto& x : img.relative) {
        auto it = seed_at.find(x.second);
        if (it != seed_at.end()) slot_seed.emplace(x.first, it->second);
        if (x.second >= img.text_off && x.second < text_end) starts.push_back(x.second);
    }
    for (u64 a = img.text_off; a + 4 <= text_end; a += 4) {
        const u32 w = img.rd32(a);
        if (sBl(w)) {
            const u64 t = a + static_cast<u64>(branchOffset(w));
            if (t >= img.text_off && t < text_end) starts.push_back(t);
            continue;
        }
        if (sRet(w) || sB(w)) {
            u64 b = a + 4;
            while (b + 4 <= text_end && b < a + 64 && (img.rd32(b) == 0 || img.rd32(b) == 0xD503201Fu)) b += 4;
            const u32 y = img.rd32(b);
            const bool frame = (y & 0xFFC07FFFu) == 0xA9807BFDu || (y & 0xFF0003FFu) == 0xD10003FFu;
            if (b + 4 <= text_end && y && b > a + 4) starts.push_back(b);
            else if (b + 4 <= text_end && sRet(w) && frame) weak.push_back(b);   // or a shrink-wrapped prologue
            continue;
        }
        if ((w & 0x9F000000u) == 0x10000000u) {   // adr
            const u64 t = static_cast<u64>(static_cast<s64>(a) + signExtend(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2), 21));
            auto it = seed_at.find(t);
            if (it != seed_at.end()) seed_refs.emplace_back(it->second, a);
            continue;
        }
        if ((w & 0x9F000000u) != 0x90000000u) continue;
        const u32 rd = w & 31;
        const u64 page = sPage(a, w);
        for (u64 b = a + 4; b < a + 32 && b + 4 <= text_end; b += 4) {
            const u32 x = img.rd32(b);
            if (((x >> 5) & 31) == rd && (x & 0xFFC00000u) == 0x91000000u) {   // add xD, xRD, #lo12
                const u64 t = page + ((x >> 10) & 0xFFF);
                auto it = seed_at.find(t);
                if (it != seed_at.end()) seed_refs.emplace_back(it->second, a);
                else if (t >= img.text_off && t < text_end && !(t & 3)) code_ptr.emplace(t, a);
                break;
            }
            if (((x >> 5) & 31) == rd && (x & 0xFFC00000u) == 0xF9400000u) {   // ldr xD, [xRD, #lo12]: a pointer slot
                auto it = slot_seed.find(page + ((x >> 10) & 0xFFF) * 8);
                if (it != slot_seed.end()) seed_refs.emplace_back(it->second, a);
                break;
            }
            if (sWrites(x, rd) || sB(x) || sBr(x)) break;
        }
    }
    for (const auto& c : code_ptr) starts.push_back(c.first);
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    const std::vector<u64> strong = starts;
    starts.insert(starts.end(), weak.begin(), weak.end());
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    auto ownerOf = [&](u64 site) {
        auto it = std::upper_bound(starts.begin(), starts.end(), site);
        return it == starts.begin() ? img.text_off : *std::prev(it);
    };
    auto strongOwner = [&](u64 site) {
        auto it = std::upper_bound(strong.begin(), strong.end(), site);
        return it == strong.begin() ? img.text_off : *std::prev(it);
    };
    auto endOf = [&](u64 f) {
        auto it = std::upper_bound(starts.begin(), starts.end(), f);
        return std::min<u64>(it == starts.end() ? text_end : *it, std::min<u64>(f + 0x4000, text_end));
    };
    // Reached: called or pointed to, or made as a code pointer (a thread / task entry) by a function that is.
    std::function<bool(u64, int)> live = [&](u64 f, int depth) -> bool {
        if (!xr.sites(f).empty() || xr.pointed(f)) return true;
        if (depth > 4) return false;
        auto range = code_ptr.equal_range(f);
        for (auto it = range.first; it != range.second; ++it) {
            const u64 o = ownerOf(it->second);
            if (o != f && live(o, depth + 1)) return true;
        }
        return false;
    };
    for (const auto& sr : seed_refs) ++seeds[sr.first].refs;
    size_t primary = 0;
    for (const auto& s : seeds) {
        primary += s.kind != 's' && s.refs;
        r.log.push_back("  seed \"" + (s.text.size() > 72 ? s.text.substr(0, 69) + "..." : s.text) + "\" (" +
                        (s.kind == 'a' ? "Sony trophy API " + s.api + (sonyApiRole(s.api) == 'u' ? ", unlock" : ", not an unlock")
                         : s.kind == 'p' ? std::string("trophy source file") : std::string("supporting only")) +
                        ") at main+" + hexOf(s.at) + ": " + std::to_string(s.refs) + " code ref(s)");
    }
    r.log.push_back("Sony NP Trophy: " + std::to_string(seeds.size()) + " seed(s) in .rodata, " + std::to_string(primary) +
                    " API / source path seed(s) used by code");
    if (!primary) return out;

    // API stubs: a small function that names exactly one API (its "not implemented" log line), or the call right
    // before a failure message that names the API (its result tested in between); {name, function} tables too.
    std::map<u64, std::string> stub_api, stub_how;
    std::set<u64> module;
    std::map<u64, std::string> member_how;
    std::map<u64, std::set<std::string>> fn_apis;
    for (const auto& sr : seed_refs) {
        if (seeds[sr.first].kind == 'a') fn_apis[ownerOf(sr.second)].insert(seeds[sr.first].api);
    }
    for (const auto& x : slot_seed) {
        auto h = rel.find(x.first + 8);
        if (seeds[x.second].kind == 'a' && h != rel.end() && h->second >= img.text_off && h->second < text_end) {
            stub_api.emplace(h->second, seeds[x.second].api);
            stub_how.emplace(h->second, "beside its name in a table at main+" + hexOf(x.first));
        }
    }
    for (const auto& sr : seed_refs) {
        const Seed& s = seeds[sr.first];
        if (s.kind != 'a') continue;
        const u64 f = ownerOf(sr.second);
        if (fn_apis[f].size() == 1 && endOf(f) - f <= 32 * 4) {
            stub_api.emplace(f, s.api);
            stub_how.emplace(f, "logs its own name");
            continue;
        }
        module.insert(f);
        member_how.emplace(f, "names " + s.api);
        for (u64 c = sr.second; c >= f + 4 && c + 40 > sr.second; c -= 4) {
            const u32 w = img.rd32(c - 4);
            if (!sBl(w)) continue;
            bool tested = false;
            for (u64 d = c; d < sr.second; d += 4) tested = tested || sTestsW0(img.rd32(d));
            if (tested) {
                const u64 callee = c - 4 + static_cast<u64>(branchOffset(w));
                stub_api.emplace(callee, s.api);
                stub_how.emplace(callee, "called before its failure message in main+" + hexOf(f));
            }
            break;
        }
    }
    for (const auto& st : stub_api) {
        for (u64 site : xr.sites(st.first)) {
            const u64 o = ownerOf(site);
            if (!stub_api.count(o) && module.insert(o).second) member_how.emplace(o, "calls " + st.second);
        }
        r.log.push_back("  " + st.second + ": stub main+" + hexOf(st.first) + " (" + stub_how[st.first] + "), " +
                        std::to_string(xr.sites(st.first).size()) + " call(s)");
    }
    for (const auto& sr : seed_refs) {
        const u64 o = ownerOf(sr.second);
        if (seeds[sr.first].kind == 'p' && !stub_api.count(o) && module.insert(o).second) member_how.emplace(o, "names the source file");
    }
    for (const auto& sr : seed_refs) {
        const u64 o = ownerOf(sr.second);
        if (seeds[sr.first].kind == 's' && !module.empty() && !stub_api.count(o) && module.insert(o).second)
            member_how.emplace(o, "names \"" + seeds[sr.first].text + "\"");
    }
    for (int round = 0; round < 2; ++round) {   // thread / task entries the module passes as code pointers
        std::vector<std::pair<u64, u64>> add;
        for (const auto& c : code_ptr) {
            if (module.count(ownerOf(c.second)) && !module.count(c.first) && !stub_api.count(c.first)) add.emplace_back(c.first, c.second);
        }
        for (const auto& a : add) {
            if (module.insert(a.first).second) member_how.emplace(a.first, "entry passed as a code pointer by main+" + hexOf(ownerOf(a.second)));
        }
    }
    std::string list;
    for (u64 f : module) {
        list += (list.empty() ? "" : "; ") + std::string("main+") + hexOf(f) + " " + member_how[f] + (live(f, 0) ? "" : ", never reached");
    }
    r.log.push_back("Sony trophy module: " + std::to_string(module.size()) + " function(s): " + list);

    // An id the trophy calls pass: constants right before a call, and a range check at the start of the caller
    // (sub wT, wR, #k; cmp wT, #n; b.hi), for the register `reg`.
    auto idRange = [&](u64 f, u32 reg, SonyPick& p) {
        for (u64 site : xr.sites(f)) {
            // The call itself, and the branches straight to it (a dispatcher's cases: mov w0, #id; b <the call>).
            std::vector<u64> from = xr.sites(site);
            from.push_back(site);
            for (u64 c0 : from)
            for (u64 c = c0; c >= c0 - 32 && c > img.text_off;) {
                c -= 4;
                const u32 w = img.rd32(c);
                if (sBl(w) || sB(w) || sBr(w)) break;
                if (!sWrites(w, reg)) continue;
                if ((w & 0x7FE00000u) == 0x52800000u) {   // movz wR / xR, #imm (hw 0)
                    const s64 v = (w >> 5) & 0xFFFF;
                    p.lo = p.lo < 0 ? v : std::min(p.lo, v);
                    p.hi = std::max(p.hi, v);
                    if (p.how.find("constants") == std::string::npos) p.how += std::string(p.how.empty() ? "" : ", ") + "constants at its calls";
                }
                break;
            }
            const u64 d = strongOwner(site);
            bool alias[32] = {};
            alias[reg] = true;
            s64 k = 0;
            for (u64 c = d; c < d + 64 && c < site; c += 4) {
                const u32 w = img.rd32(c);
                const u32 rd = w & 31, rn = (w >> 5) & 31;
                if ((w & 0xFFC00000u) == 0x51000000u && alias[rn]) {   // sub wT, wR, #k
                    k = (w >> 10) & 0xFFF;
                    alias[rd] = true;
                    continue;
                }
                if ((w & 0xFFE0FFE0u) == 0x2A0003E0u && alias[(w >> 16) & 31]) {   // mov wT, wR
                    alias[rd] = true;
                    continue;
                }
                if ((w & 0xFFC0001Fu) == 0x7100001Fu && alias[rn]) {   // cmp wT, #n, then b.hi / b.hs within 3
                    const s64 n = (w >> 10) & 0xFFF;
                    for (u64 b = c + 4; b < c + 16; b += 4) {
                        const u32 y = img.rd32(b);
                        if ((y & 0xFF000010u) != 0x54000000u) continue;
                        const u32 cond = y & 15;
                        // hi / hs skip out of range, ls / lo go to the in-range path; unsigned, so >= k too
                        const s64 top = cond == 8 || cond == 9 ? k + n : cond == 2 || cond == 3 ? k + n - 1 : -1;
                        if (top >= 0) {
                            p.lo = p.lo < 0 ? k : std::min(p.lo, k);
                            p.hi = std::max(p.hi, top);
                            p.how += std::string(p.how.empty() ? "" : ", ") + "range check " + std::to_string(k) + ".." +
                                     std::to_string(top) + " in main+" + hexOf(d);
                        }
                        break;
                    }
                    break;
                }
                if (sBl(w)) break;
            }
        }
    };
    auto addPick = [&](u64 f, u32 reg, const std::string& method, int rank, const std::string& why) {
        SonyPick p;
        p.t.address = f;
        p.t.arg_register = reg;
        p.t.first_instruction = img.rd32(f);
        p.t.method = method + "(number)";
        p.rank = rank;
        idRange(f, reg, p);
        r.log.push_back("  candidate " + method + " at " + hexOf(f) + " (number id in w" + std::to_string(reg) + ", " + why +
                        (p.hi >= 0 ? "; ids " + std::to_string(p.lo) + ".." + std::to_string(p.hi) + " from " + p.how : "") + ")");
        out.push_back(p);
    };
    // A stub: returns 0 within 8 instructions, calls and loads nothing PC-relative; x3: stores to [x3]; minus:
    // stores -1 there.
    auto stubBody = [&](u64 c, bool& x3, bool& minus) {
        x3 = minus = false;
        bool zero = false;
        s32 m1 = -1;
        for (int k = 0; k < 8 && c + 4 * k + 4 <= text_end; ++k) {
            const u32 w = img.rd32(c + 4u * k);
            if (sRet(w)) return zero;
            if (sBl(w) || sB(w) || sBr(w) || (w & 0x1F000000u) == 0x10000000u) return false;
            if (w == 0x2A1F03E0u || w == 0x52800000u || w == 0xAA1F03E0u || w == 0xD2800000u) zero = true;
            else if (sWrites(w, 0)) zero = false;
            if ((w & 0xFFFFFFE0u) == 0x12800000u) m1 = static_cast<s32>(w & 31);   // movn wK, #0: -1
            if ((w & 0xBFC003E0u) == 0xB9000060u) {                               // str w / x, [x3, #imm]
                x3 = true;
                minus = minus || static_cast<s32>(w & 31) == m1;
            }
        }
        return false;
    };
    // A call with an id in w2 and x3 = a stack slot (sp / x29 + imm); minus: the caller set that slot to -1.
    auto argShape = [&](u64 fn, u64 site, bool& w2, bool& x3, bool& minus) {
        w2 = x3 = minus = false;
        u32 base = 0, off = 0;
        for (u64 c = site >= 32 ? site - 32 : 0; c < site; c += 4) {
            const u32 w = img.rd32(c);
            if (sBl(w)) {
                w2 = x3 = false;
                continue;
            }
            if ((w & 0xFFC0001Fu) == 0x91000003u && sStack((w >> 5) & 31)) {
                x3 = true;
                base = (w >> 5) & 31;
                off = (w >> 10) & 0xFFF;
            } else if (sWrites(w, 3)) {
                x3 = false;
            }
            if (sWrites(w, 2)) w2 = true;
        }
        if (!x3) return;
        s32 m1 = -1;
        for (u64 c = fn; c < site; c += 4) {
            const u32 w = img.rd32(c);
            if ((w & 0xFFFFFFE0u) == 0x12800000u) m1 = static_cast<s32>(w & 31);
            if ((w & 0xFFC00000u) == 0xB9000000u && static_cast<s32>(w & 31) == m1 && ((w >> 5) & 31) == base && ((w >> 10) & 0xFFF) * 4 == off)
                minus = true;
        }
    };

    // 1. Named unlock stubs (and the other API stubs, logged as seeds only).
    for (const auto& st : stub_api) {
        const u64 f = st.first;
        const std::string what = st.second + " stub at main+" + hexOf(f);
        const char role = sonyApiRole(st.second);
        if (role != 'u') {
            r.log.push_back("  left out " + what + ": " + (role == 'q' ? "a query" : "setup or teardown") +
                            " API, only a seed to find the trophy module");
            continue;
        }
        size_t live_callers = 0;
        bool w2 = false, x3 = false, minus = false;
        for (u64 site : xr.sites(f)) {
            const u64 o = ownerOf(site);
            if (o == f || !live(o, 0)) continue;
            ++live_callers;
            bool a, b, c;
            argShape(o, site, a, b, c);
            w2 = w2 || a;
            x3 = x3 || b;
        }
        if (!live_callers && !xr.pointed(f)) {
            r.log.push_back("  left out " + what + ": " +
                            (xr.sites(f).empty() ? "disabled on Switch (nothing calls it)" : "called only from code nothing reaches"));
            continue;
        }
        bool body_x3 = false;
        stubBody(f, body_x3, minus);
        if (!w2 && !body_x3) {
            r.log.push_back("  left out " + what + ": no trophy id in w2 at its calls (Sony's order: ctx x0, handle x1, id w2, "
                            "platinum x3)");
            continue;
        }
        if (!usable(f, what)) continue;
        addPick(f, 2, st.second, 3, std::string("named stub, ") + std::to_string(live_callers) + " live call(s)" +
                                        (body_x3 ? ", writes the platinum flag at x3" : ", callers set w2"));
    }
    // 2. Unnamed unlock calls in the module: (ctx, handle, w2, &out) to a stub that returns 0, out = -1.
    std::set<u64> seen, workers;
    for (u64 wf : module) {
        for (u64 s = wf; s + 4 <= endOf(wf); s += 4) {
            const u32 w = img.rd32(s);
            if (!sBl(w)) continue;
            const u64 c = s + static_cast<u64>(branchOffset(w));
            if (stub_api.count(c) || module.count(c) || !seen.insert(c).second) continue;
            bool w2, x3, minus;
            argShape(wf, s, w2, x3, minus);
            bool sx3, sminus;
            if (!w2 || !x3 || !stubBody(c, sx3, sminus) || !(minus || sminus)) continue;
            const std::string what = "sceNpTrophyUnlockTrophy-shaped stub sub_" + hexOf(c).substr(2);
            bool only = true;
            for (u64 site : xr.sites(c)) only = only && module.count(ownerOf(site));
            if (!only) {
                r.log.push_back("  left out " + what + ": also called outside the trophy module (a shared stub)");
                continue;
            }
            if (!live(wf, 0)) {
                r.log.push_back("  left out " + what + ": its caller main+" + hexOf(wf) + " is never reached");
                continue;
            }
            if (!usable(c, what)) continue;
            workers.insert(wf);
            addPick(c, 2, what, 2, "called by main+" + hexOf(wf) + " with x3 = a stack slot set to -1, returns 0");
        }
    }
    // 3. The main thread's entry: stores its integer argument in a heap node's field the module reads back.
    std::set<u32> read_back;   // 32-bit fields the module loads (not from the stack)
    for (u64 f : module) {
        for (u64 c = f; c + 4 <= endOf(f); c += 4) {
            const u32 w = img.rd32(c);
            if ((w & 0xFFC00000u) == 0xB9400000u && !sStack((w >> 5) & 31)) read_back.insert(((w >> 10) & 0xFFF) * 4);
        }
    }
    for (u64 e : module) {
        if (workers.count(e) || std::any_of(out.begin(), out.end(), [&](const SonyPick& p) { return p.t.address == e; })) continue;
        s32 src[32];
        for (u32 k = 0; k < 32; ++k) src[k] = k <= 3 ? static_cast<s32>(k) : -1;
        s32 param = -1;
        u32 field = 0;
        bool node[32] = {};   // holds a pointer a call just returned (the allocator's new node)
        std::map<u32, s32> spilled;   // stack slot (sp / x29 + offset) -> parameter, across calls
        for (u64 c = e; c < e + 48 * 4 && c + 4 <= endOf(e); c += 4) {
            const u32 w = img.rd32(c);
            if (sRet(w)) break;
            if ((w & 0xFFC00000u) == 0xB9000000u && sStack((w >> 5) & 31)) {   // str wS, [sp, #off]: a spill
                spilled[((w >> 5) & 31) * 0x10000u + ((w >> 10) & 0xFFF)] = src[w & 31];
                continue;
            }
            if ((w & 0xFFC00000u) == 0xB9400000u && sStack((w >> 5) & 31)) {   // ldr wD, [sp, #off]: its reload
                auto it = spilled.find(((w >> 5) & 31) * 0x10000u + ((w >> 10) & 0xFFF));
                src[w & 31] = it == spilled.end() ? -1 : it->second;
                node[w & 31] = false;
                continue;
            }
            if ((w & 0xFFC00000u) == 0xB9000000u && src[w & 31] >= 0 && node[(w >> 5) & 31] &&
                read_back.count(((w >> 10) & 0xFFF) * 4)) {   // str wS, [node, #off]
                param = src[w & 31];
                field = ((w >> 10) & 0xFFF) * 4;
                break;
            }
            if ((w & 0xFFE0FFE0u) == 0x2A0003E0u) {   // mov wS, wK
                src[w & 31] = src[(w >> 16) & 31];
                node[w & 31] = false;
                continue;
            }
            if ((w & 0xFFE0FFE0u) == 0xAA0003E0u) {   // mov xD, xS
                node[w & 31] = node[(w >> 16) & 31];
                src[w & 31] = -1;
                continue;
            }
            if (sBl(w)) {
                for (u32 k = 0; k <= 18; ++k) src[k] = -1, node[k] = false;
                node[0] = true;
                continue;
            }
            for (u32 k = 0; k < 31; ++k) {
                if (sWrites(w, k)) src[k] = -1, node[k] = false;
            }
        }
        if (param < 0) continue;
        size_t outside = 0, total = xr.sites(e).size();
        for (u64 site : xr.sites(e)) outside += !module.count(ownerOf(site));
        const std::string what = "trophy unlock queue sub_" + hexOf(e).substr(2);
        if (!outside) {
            r.log.push_back("  left out " + what + ": only the trophy module calls it");
            continue;
        }
        if (!usable(e, what)) continue;
        addPick(e, static_cast<u32>(param), what, 4,
                "stores w" + std::to_string(param) + " at +" + hexOf(field) + " of a new node the module reads back, " +
                    std::to_string(outside) + " of " + std::to_string(total) + " call(s) from the game");
    }
    std::stable_sort(out.begin(), out.end(), [](const SonyPick& a, const SonyPick& b) { return a.rank > b.rank; });
    return out;
}

Result makeNative(const std::string& main_nso, const std::vector<std::string>& string_ids) {
    Result r;
    r.engine = "native";
    Image img;
    if (!loadImage(main_nso, img, r.why)) return r;
    buildId(img, r);
    const Xrefs xr(img);
    const u64 text_end = img.text_off + img.text_size;
    const std::map<u64, std::string> managed_names = managedMethodNames(img);   // C# ports: method names
    auto managedName = [&](u64 f) {
        auto it = managed_names.find(f);
        return it == managed_names.end() ? std::string() : it->second;
    };
    std::vector<std::string> ids;
    for (const auto& s : string_ids) {
        if (!s.empty() && s.size() < 256 && std::find(ids.begin(), ids.end(), s) == ids.end()) ids.push_back(s);
    }

    struct Pick {
        Target t;
        char kind = 0;     // 'i' a number, 's' a C string, 'w' a UTF-16 string, 'o' a string object (len +16, chars +20)
        int rank = 0;
        s64 max_value = -1;
        bool trophy_command = false;   // a script command named TROPHY_..: Sony's word, its numbers are PSN trophy ids
    };
    std::vector<Pick> picks;
    auto usable = [&](u64 addr, const std::string& what) {
        const u32 first = img.rd32(addr);
        if (!movable(first)) {
            r.log.push_back("  left out " + what + ": starts with a PC-relative instruction");
            return false;
        }
        if (xr.sites(addr).empty() && xr.pointed(addr) == 0) {
            r.log.push_back("  left out " + what + ": nothing calls it on Switch");
            return false;
        }
        // A check (IsAchievementUnlocked) returns what its callers test right away; an unlock's result goes unused.
        size_t tested = 0, sites = 0;
        for (u64 site : xr.sites(addr)) {
            ++sites;
            for (u64 c = site + 4; c < site + 12 && c + 4 <= text_end; c += 4) {
                const u32 y = img.rd32(c);
                const bool on_w0 = ((y & 0x7E000000u) == 0x34000000u && (y & 31) == 0) ||        // cbz/cbnz w0
                                   ((y & 0x7E000000u) == 0x36000000u && (y & 31) == 0) ||        // tbz/tbnz w0
                                   ((y & 0x7F20001Fu) == 0x6B00001Fu && ((y >> 5) & 31) == 0) ||  // cmp w0, wM
                                   ((y & 0x7F80001Fu) == 0x7100001Fu && ((y >> 5) & 31) == 0) ||  // cmp w0, #imm
                                   ((y & 0x7F80001Fu) == 0x7200001Fu && ((y >> 5) & 31) == 0);    // tst w0, #imm
                if (on_w0) {
                    ++tested;
                    break;
                }
                if ((y & 31) == 0 || (y & 0xFC000000u) == 0x94000000u) break;   // w0 replaced, another call
            }
        }
        if (sites >= 3 && tested * 2 > sites) {
            r.log.push_back("  left out " + what + ": " + std::to_string(tested) + " of " + std::to_string(sites) +
                            " callers test its result right away (a check, not an unlock)");
            return false;
        }
        return true;
    };

    // Exported functions by address, for "who calls this": a call site belongs to the last function starting before it.
    std::vector<std::pair<u64, std::string>> sym_at;
    for (u64 o = img.dynsym; img.dynsym_size && o + 24 <= img.dynsym + img.dynsym_size; o += 24) {
        const u32 name = img.rd32(o);
        const u64 value = img.rd64(o + 8);
        if ((img.mem.size() > o + 4 ? img.mem[o + 4] & 0xF : 0) != 2 || value <= img.text_off || value >= text_end ||
            name >= img.dynstr_size)
            continue;
        NativeName n;
        const std::string mangled = cstrAt(img, img.dynstr + name, 512);
        sym_at.emplace_back(value, demangleFirst(mangled, n) ? (n.scope.empty() ? n.name : n.scope + "::" + n.name) : mangled);
    }
    std::sort(sym_at.begin(), sym_at.end());

    // 1. Exported symbols: Achievements::Unlock(int), UnlockTrophy(const char*)...
    // Another platform's (PS4Trophy::Unlock, SteamAchievements::Set...): a port from PS4 / PS5 can keep that code with
    // a Switch stub under it. Kept, after every other candidate, when the game calls it from a function that isn't
    // another platform's or a sample's; one nothing calls was disabled for the Switch, and a hook there never runs.
    size_t nsyms = 0;
    for (u64 o = img.dynsym; img.dynsym_size && o + 24 <= img.dynsym + img.dynsym_size; o += 24) {
        const u32 name = img.rd32(o);
        const u8 info = img.mem.size() > o + 4 ? img.mem[o + 4] : 0;
        const u64 value = img.rd64(o + 8);
        if ((info & 0xF) != 2 || value <= img.text_off || value >= text_end || name >= img.dynstr_size) continue;   // STT_FUNC
        ++nsyms;
        const std::string mangled = cstrAt(img, img.dynstr + name, 512);
        NativeName n;
        if (!demangleFirst(mangled, n) || !n.kind) continue;
        const std::string full = n.scope.empty() ? n.name : n.scope + "::" + n.name;
        if (!analyzer::achievementWord(lower(full))) continue;
        std::string reason;
        bool other = false;
        if (!unlockingName(n.name, n.scope, reason)) {
            if (reason != "other platform's code") {
                r.log.push_back("  left out " + full + ": " + reason);
                continue;
            }
            std::string by;
            for (u64 site : xr.sites(value)) {
                auto o = std::upper_bound(sym_at.begin(), sym_at.end(), std::make_pair(site, std::string("\xff")));
                const std::string owner = o == sym_at.begin() ? std::string() : std::prev(o)->second;
                const std::string lo = lower(owner);
                if (otherPlatform(owner) || contains(lo, "sample") || contains(lo, "example") || contains(lo, "demo") ||
                    contains(lo, "test"))
                    continue;
                by = owner.empty() ? "unnamed code" : owner;
                break;
            }
            if (by.empty()) {
                r.log.push_back("  left out " + full + ": another platform's unlock, " +
                                (xr.sites(value).empty() ? std::string("disabled on Switch (nothing calls it)")
                                                         : std::string("called only by other platforms' code")));
                continue;
            }
            r.log.push_back("  kept " + full + ": another platform's unlock, called by " + by);
            other = true;
        }
        // SetTrophy(int) on a results screen is a cup, not an achievement: numbers need a real unlock verb, and
        // screens / menus are UI.
        const std::string ln = lower(n.name), ls = lower(n.scope);
        if (ln.rfind("set", 0) == 0 && n.kind != 's' && n.kind != 'w') {
            r.log.push_back("  left out " + full + ": a setter");
            continue;
        }
        if (contains(ls, "screen") || contains(ls, "menu") || contains(ls, "hud") || contains(ls, "result") ||
            contains(ls, "widget") || contains(ls, "popup")) {
            r.log.push_back("  left out " + full + ": UI");
            continue;
        }
        if (!usable(value, full)) continue;
        if (std::any_of(picks.begin(), picks.end(), [&](const Pick& p) { return p.t.address == value; })) continue;
        Pick p;
        p.kind = n.kind == 'e' ? 'i' : n.kind;
        p.t.address = value;
        p.t.first_instruction = img.rd32(value);
        p.t.arg_register = voteRegister(img, xr.sites(value), p.kind != 'i', n.nested ? 1 : 0, p.max_value);
        p.t.method = full + (p.kind == 'i' ? "(number)" : "(name)");
        const std::string l = lower(n.name);
        p.rank = other ? 0
                       : (contains(l, "unlock") || contains(l, "award") || contains(l, "grant") || contains(l, "trigger") ? 2 : 1) +
                             static_cast<int>(xr.sites(value).size() > 0);
        r.log.push_back("candidate " + p.t.method + " at main+" + hexOf(value) + " (symbol, x" + std::to_string(p.t.arg_register) +
                        ", " + std::to_string(xr.sites(value).size()) + " call(s))");
        picks.push_back(p);
    }
    if (nsyms) r.log.push_back(std::to_string(nsyms) + " exported functions");

    // 2. The known ids as strings in main, and the one function they are passed to (adrp + add, or a pointer
    // loaded from .data, then a call within a few instructions with that register untouched).
    if (picks.empty() && !ids.empty()) {
        std::unordered_map<std::string, size_t> want;
        for (size_t i = 0; i < ids.size(); ++i) want.emplace(ids[i], i);
        std::unordered_map<u64, std::pair<size_t, bool>> str;   // address -> (id, wide)
        const u64 ro_end = img.data_off + img.data_size;
        for (u64 a = img.ro_off; a < ro_end; ++a) {
            if (a > img.ro_off && img.mem[a - 1] != 0) continue;
            size_t n = 0;
            while (a + n < ro_end && n < 130 && img.mem[a + n]) ++n;
            if (n >= 3 && n <= 128) {
                auto it = want.find(idOf(std::string(reinterpret_cast<const char*>(&img.mem[a]), n)));
                if (it != want.end()) str.emplace(a, std::make_pair(it->second, false));
            }
            if ((a & 1) == 0 && a + 4 < ro_end && img.mem[a + 1] == 0 && img.mem[a] > ' ') {   // UTF-16, ASCII
                std::string w;
                for (u64 b = a; b + 1 < ro_end && w.size() < 130 && img.mem[b + 1] == 0 && img.mem[b]; b += 2) w += static_cast<char>(img.mem[b]);
                auto it = want.find(idOf(w));
                if (it != want.end()) str.emplace(a, std::make_pair(it->second, true));
            }
        }
        std::unordered_map<u64, u64> slot_of;   // .data slot -> string address
        for (const auto& x : img.relative) {
            if (str.count(x.second)) slot_of.emplace(x.first, x.second);
        }
        r.log.push_back(std::to_string(str.size()) + " of " + std::to_string(ids.size()) + " known ids are strings in main");
        struct Use {
            std::vector<size_t> ids;
            bool wide = false;
            std::vector<std::pair<u64, size_t>> calls;   // (call site, id)
        };
        std::map<std::pair<u64, u32>, Use> uses;   // (callee, register)
        // From the instruction that put an id's address in `reg` to the next bl, with reg untouched (mov followed).
        auto follow = [&](u64 from, u32 reg, size_t id, bool wide) {
            for (u64 c = from + 4; c < from + 48 && c + 4 <= text_end; c += 4) {
                const u32 y = img.rd32(c);
                if ((y & 0xFC000000u) == 0x94000000u) {   // bl
                    if (reg <= 7) {
                        Use& u = uses[{c + static_cast<u64>(branchOffset(y)), reg}];
                        u.ids.push_back(id);
                        u.wide = wide;
                        u.calls.push_back({c, id});
                    }
                    return;
                }
                if ((y & 0xFFE0FFE0u) == 0xAA0003E0u && ((y >> 16) & 31) == reg) {   // mov xD, xREG
                    reg = y & 31;
                    continue;
                }
                const bool store = (y & 0x3A000000u) == 0x38000000u && ((y >> 22) & 1) == 0;
                if ((y & 31) == reg && !store) return;   // overwritten
                if ((y & 0x7C000000u) == 0x14000000u || (y & 0xFE1F0000u) == 0xD61F0000u) return;   // b, br, ret
            }
        };
        size_t by_adr = 0;
        for (u64 a = img.text_off; !str.empty() && a + 4 <= text_end; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0x9F000000u) == 0x10000000u) {   // adr: a string within 1 MB of the code
                s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
                if (imm & (1 << 20)) imm -= 1 << 21;
                auto s = str.find(a + static_cast<u64>(imm));
                if (s != str.end()) {
                    ++by_adr;
                    follow(a, w & 31, s->second.first, s->second.second);
                }
                continue;
            }
            if ((w & 0x9F000000u) != 0x90000000u) continue;   // adrp
            const u32 rd = w & 31;
            s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
            if (imm & (1 << 20)) imm -= 1 << 21;
            const u64 page = (a & ~0xFFFull) + static_cast<u64>(imm << 12);
            for (u64 b = a + 4; b < a + 24 && b + 4 <= text_end; b += 4) {
                const u32 x = img.rd32(b);
                if (((x >> 5) & 31) != rd) continue;
                u64 target = 0;
                if ((x & 0xFF800000u) == 0x91000000u) target = page + ((x >> 10) & 0xFFF);                    // add
                else if ((x & 0xFFC00000u) == 0xF9400000u) target = slot_of.count(page + ((x >> 10) & 0xFFF) * 8)   // ldr
                                                                         ? slot_of[page + ((x >> 10) & 0xFFF) * 8] : 0;
                else break;
                auto s = str.find(target);
                if (s == str.end()) break;
                follow(b, x & 31, s->second.first, s->second.second);
                break;
            }
        }
        if (by_adr) r.log.push_back(std::to_string(by_adr) + " id reference(s) through a single adr");
        for (const auto& u : uses) {
            std::vector<size_t> distinct = u.second.ids;
            std::sort(distinct.begin(), distinct.end());
            distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
            const u64 f = u.first.first;
            const size_t all = xr.sites(f).size();
            const std::string what = "the function at main+" + hexOf(f) + " (" + std::to_string(distinct.size()) + " ids in x" +
                                     std::to_string(u.first.second) + ", " + std::to_string(all) + " calls)";
            if (distinct.size() < std::min<size_t>(2, str.size())) continue;
            if (all > u.second.ids.size() * 3 + 2) {
                r.log.push_back("  left out " + what + ": called with much else (a string helper)");
                continue;
            }
            if (!usable(f, what)) continue;
            Pick p;
            p.kind = u.second.wide ? 'w' : 's';
            p.t.address = f;
            p.t.arg_register = u.first.second;
            p.t.first_instruction = img.rd32(f);
            p.t.method = "sub_" + hexOf(f).substr(2) + "(id string)";
            p.rank = static_cast<int>(distinct.size());
            r.log.push_back("candidate " + what);
            picks.push_back(p);
        }
    // 2b. Managed string objects (MonoGame BRUTE ports: Slay the Spire, TowerFall): each literal is made once at
    //     startup by a string helper (`x0 = AllocConstString(L"ID", n)`) and kept in a global (`str x0, [slot]`);
    //     the game loads that global and passes the object on. The function most ids' objects go to is the unlock;
    //     the object is {header 16 bytes, s32 length, UTF-16 chars} as in il2cpp, so the System.String hook reads it.
    if (picks.empty()) {
        // Every string the helper makes is followed, the list's ids and the others (kOther): an unlock is passed
        // almost only the list's ids (a few Switch-only ones aside); a function passed mostly other strings has keys of its own that share a few
        // names with the achievements (Slay the Spire's boss keys: AUTOMATON, COLLECTOR... also achievements).
        const size_t kOther = static_cast<size_t>(-1);
        std::unordered_map<u64, size_t> slot_id;
        for (const auto& u : uses) {
            const u64 f = u.first.first;
            if (u.first.second != 0 || xr.sites(f).size() <= u.second.ids.size() * 3 + 2) continue;   // helpers only
            std::unordered_map<u64, size_t> listed(u.second.calls.begin(), u.second.calls.end());
            for (u64 site : xr.sites(f)) {
                auto li = listed.find(site);
                const std::pair<u64, size_t> cs{site, li == listed.end() ? kOther : li->second};
                u64 known[32] = {};
                for (u64 c = cs.first + 4; c < cs.first + 40 && c + 4 <= text_end; c += 4) {
                    const u32 y = img.rd32(c);
                    const u32 rd = y & 31, rn = (y >> 5) & 31;
                    if ((y & 0x9F000000u) == 0x90000000u) {   // adrp
                        s64 imm = static_cast<s64>(((y >> 29) & 3) | (((y >> 5) & 0x7FFFF) << 2));
                        if (imm & (1 << 20)) imm -= 1 << 21;
                        known[rd] = (c & ~0xFFFull) + static_cast<u64>(imm << 12);
                    } else if ((y & 0xFFC00000u) == 0x91000000u && known[rn]) {   // add xD, xN, #imm
                        known[rd] = known[rn] + ((y >> 10) & 0xFFF);
                    } else if ((y & 0xFFC00000u) == 0xF9400000u && known[rn]) {   // ldr xD, [xN, #imm]: a GOT entry
                        const u64 at = known[rn] + ((y >> 10) & 0xFFF) * 8;
                        known[rd] = at + 8 <= img.mem.size() ? img.rd64(at) : 0;
                    } else if ((y & 0xFFC0001Fu) == 0xF9000000u) {   // str x0, [xS, #imm]: the global
                        if (known[rn]) {
                            const u64 g = known[rn] + ((y >> 10) & 0xFFF) * 8;
                            if (cs.second != kOther || !slot_id.count(g)) slot_id[g] = cs.second;
                        }
                        break;
                    } else if (rd == 0 || (y & 0xFC000000u) == 0x94000000u) {
                        break;   // x0 replaced, or another call
                    } else if ((y & 0x3A000000u) != 0x38000000u || ((y >> 22) & 1)) {
                        known[rd] = 0;
                    }
                }
            }
        }
        if (!slot_id.empty()) {
            std::map<std::pair<u64, u32>, Use> saved;
            saved.swap(uses);   // follow() fills `uses`: the objects' calls, apart from the literals'
            for (u64 a = img.text_off; a + 4 <= text_end; a += 4) {
                const u32 w = img.rd32(a);
                if ((w & 0x9F000000u) != 0x90000000u) continue;
                const u32 rd = w & 31;
                s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
                if (imm & (1 << 20)) imm -= 1 << 21;
                u64 reg_value = (a & ~0xFFFull) + static_cast<u64>(imm << 12);
                u32 reg = rd;
                for (u64 b = a + 4; b < a + 20 && b + 4 <= text_end; b += 4) {
                    const u32 x = img.rd32(b);
                    if ((x & 0xFFC00000u) != 0xF9400000u || ((x >> 5) & 31) != reg) continue;
                    const u64 at = reg_value + ((x >> 10) & 0xFFF) * 8;
                    auto it = slot_id.find(at);
                    if (it != slot_id.end()) {   // the object itself
                        follow(b, x & 31, it->second, true);
                        break;
                    }
                    if (at + 8 > img.mem.size()) break;
                    reg_value = img.rd64(at);   // through a GOT entry to the global
                    reg = x & 31;
                    if (!slot_id.count(reg_value)) break;
                }
            }
            size_t listed_slots = 0;
            for (const auto& x : slot_id) listed_slots += x.second != kOther;
            r.log.push_back(std::to_string(listed_slots) + " ids kept as string objects in globals (made by a string helper, " +
                            std::to_string(slot_id.size() - listed_slots) + " other strings)");
            for (const auto& u : uses) {
                std::vector<size_t> distinct;
                size_t others = 0;
                for (size_t id : u.second.ids) {
                    if (id == kOther) ++others;
                    else distinct.push_back(id);
                }
                std::sort(distinct.begin(), distinct.end());
                distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
                if (distinct.empty()) continue;
                const u64 f = u.first.first;
                const std::string what = "the function at main+" + hexOf(f) + " (" + std::to_string(distinct.size()) +
                                         " id objects in x" + std::to_string(u.first.second) + ", " +
                                         std::to_string(xr.sites(f).size()) + " calls)";
                if (distinct.size() < std::min<size_t>(2, listed_slots)) continue;
                const size_t listed_calls = u.second.ids.size() - others;
                if (others * 2 > listed_calls) {   // over a third other strings: an unlock gets almost only ids
                    r.log.push_back("  left out " + what + ": passed " + std::to_string(others) + " other strings and " +
                                    std::to_string(listed_calls) + " ids (keys of its own)");
                    continue;
                }
                const std::string name = managedName(f);
                if (!name.empty() && queryName(name)) {
                    r.log.push_back("  left out " + what + ": " + name + " asks, doesn't unlock");
                    continue;
                }
                if (xr.sites(f).size() > listed_calls * 3 + 2) {
                    r.log.push_back("  left out " + what + ": called with much else" + (name.empty() ? "" : " (" + name + ")"));
                    continue;
                }
                // A list of all achievements built in one place (a menu's items) isn't an unlock: its calls with
                // ids sit together in one function; unlocks are spread over the game.
                u64 lo = ~0ull, hi = 0;
                for (const auto& cs : u.second.calls) {
                    lo = std::min(lo, cs.first);
                    hi = std::max(hi, cs.first);
                }
                if (distinct.size() >= 5 && hi - lo < 0x2000) {
                    r.log.push_back("  left out " + what + ": all its id calls are within " + std::to_string(hi - lo) +
                                    " bytes (a list built in one place, not unlocks)");
                    continue;
                }
                if (!usable(f, what)) continue;
                Pick p;
                p.kind = 'o';
                p.t.address = f;
                p.t.arg_register = u.first.second;
                p.t.first_instruction = img.rd32(f);
                p.t.method = (name.empty() ? "sub_" + hexOf(f).substr(2) : name) + "(id string object)";
                p.rank = static_cast<int>(distinct.size());
                r.log.push_back("candidate " + what + (name.empty() ? "" : ": " + name));
                picks.push_back(p);
            }
            uses.swap(saved);
        }
    }
    }   // 2.
    // 3. Script commands: engines register their script functions as {name, handler} pairs in .data
    //    (Persona 5 Royal's TROPHY_REQUEST). A handler reads its arguments from the script VM and ends with the
    //    game's own unlock: its last call before ret, with the id moved from an earlier call's result
    //    (`mov w1, w0; ...; bl unlock`). Every such command that lands on the same function counts as a vote.
    if (picks.empty()) {
        std::vector<u64> slots;
        for (const auto& x : img.relative) slots.push_back(x.first);
        std::sort(slots.begin(), slots.end());
        std::map<std::pair<u64, u32>, std::vector<std::string>> unlocks;   // (function, register) -> commands
        for (const auto& x : img.relative) {
            if ((x.first & 7) || x.second < img.ro_off || x.second >= img.ro_off + img.ro_size) continue;
            if (!std::binary_search(slots.begin(), slots.end(), x.first + 8)) continue;
            const u64 handler = img.rd64(x.first + 8);
            if (handler < img.text_off || handler >= text_end) continue;
            const std::string name = cstrAt(img, x.second, 80);
            const std::string l = lower(name);
            if (name.size() < 4 || !analyzer::achievementWord(l)) continue;
            bool ident = true;
            for (char ch : name) ident = ident && identChar(ch);
            if (!ident) continue;
            const char* not_prefix[] = {"get", "is", "has", "check", "show", "display", "reset", "clear", "open", "draw"};
            bool skip = false;
            for (const char* np : not_prefix) skip = skip || l.rfind(np, 0) == 0;
            if (skip || contains(l, "reset") || contains(l, "clear") || contains(l, "debug")) continue;
            // The handler's last bl before its first ret; the register its id is in: wN set by `mov wN, w0`
            // (an earlier call's result) in the few instructions before.
            u64 last = 0;
            u32 reg = 32;
            for (int k = 0; k < 64; ++k) {
                const u64 a = handler + 4ull * k;
                const u32 w = img.rd32(a);
                if ((w & 0xFC000000u) == 0x94000000u) {
                    last = a + branchOffset(w);
                    reg = 32;
                    for (int j = 1; j <= 4; ++j) {
                        const u32 p = img.rd32(a - 4ull * j);
                        if ((p & 0xFFFFFFE0u) == 0x2A0003E0u && (p & 31) <= 3) {   // mov wN, w0
                            reg = p & 31;
                            break;
                        }
                    }
                }
                if (w == 0xD65F03C0u) break;
            }
            if (!last || reg > 3 || last < img.text_off || last >= text_end) {
                r.log.push_back("  script command " + name + " (handler " + hexOf(handler) + "): no final call with an id");
                continue;
            }
            unlocks[{last, reg}].push_back(name);
        }
        for (const auto& u : unlocks) {
            std::string names;
            for (const auto& n : u.second) names += (names.empty() ? "" : ", ") + n;
            const std::string what = "the function the script commands " + names + " end with";
            r.log.push_back("  " + what + ": " + hexOf(u.first.first) + " (w" + std::to_string(u.first.second) + ")");
            if (!usable(u.first.first, what)) continue;
            Pick p;
            p.kind = 'i';
            p.t.address = u.first.first;
            p.t.first_instruction = img.rd32(u.first.first);
            p.t.arg_register = u.first.second;
            p.t.method = "script " + names + " -> main+" + hexOf(u.first.first) + "(number)";
            p.rank = static_cast<int>(u.second.size());
            for (const auto& n : u.second) p.trophy_command = p.trophy_command || contains(lower(n), "trophy");
            picks.push_back(p);
        }
    }
    // 4. Ids read from main itself, for C# ports whose ids don't match the PC list (or with no list): string
    //    literals made into objects at startup and kept in globals (see 2b), loaded into an argument register
    //    right before a call. The function called with many id-shaped literals (DARKWORLD_BOSS_A, QUEST_B...)
    //    from all over the game is the unlock; the literals become the list. TowerFall's port emptied its
    //    UnlockAchievement to a bare ret, but the 18 calls with their ids are still there.
    if (picks.empty()) {
        auto page = [](u64 at, u32 w) {
            s64 imm = static_cast<s64>(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2));
            if (imm & (1 << 20)) imm -= 1 << 21;
            return (at & ~0xFFFull) + static_cast<u64>(imm << 12);
        };
        auto idShaped = [](const std::string& t) {
            if (t.size() < 3 || t.size() > 64) return false;
            bool letter = false;
            for (char ch : t) {
                if (ch >= 'A' && ch <= 'Z') letter = true;
                else if (!(ch >= '0' && ch <= '9') && ch != '_') return false;
            }
            return letter;
        };
        // global -> literal: "adrp x0, lit; add x0; ... bl helper; ...; str x0, [global]" (through a GOT entry).
        std::unordered_map<u64, std::string> lit;
        for (u64 a = img.text_off; a + 8 <= text_end; a += 4) {
            const u32 w = img.rd32(a), x = img.rd32(a + 4);
            if ((w & 0x9F00001Fu) != 0x90000000u || (x & 0xFFC003FFu) != 0x91000000u) continue;   // adrp x0; add x0, x0
            const u64 at = page(a, w) + ((x >> 10) & 0xFFF);
            if (at < img.ro_off || at + 2 > img.ro_off + img.ro_size || (at & 1)) continue;
            std::string t;
            for (u64 b = at; b + 1 < img.ro_off + img.ro_size && t.size() < 66 && img.mem[b] && img.mem[b + 1] == 0; b += 2) {
                t += static_cast<char>(img.mem[b]);
            }
            if (!idShaped(t)) continue;
            u64 known[32] = {};
            bool called = false;
            for (u64 c = a + 8; c < a + 48 && c + 4 <= text_end; c += 4) {
                const u32 y = img.rd32(c);
                const u32 rd = y & 31, rn = (y >> 5) & 31;
                if ((y & 0xFC000000u) == 0x94000000u) {
                    if (called) break;
                    called = true;
                } else if (!called) {
                    if (rd == 0 && (y & 0x3A000000u) != 0x38000000u) break;   // x0 replaced before the call
                } else if ((y & 0x9F000000u) == 0x90000000u) {
                    known[rd] = page(c, y);
                } else if ((y & 0xFFC00000u) == 0xF9400000u && known[rn]) {
                    const u64 slot = known[rn] + ((y >> 10) & 0xFFF) * 8;
                    known[rd] = slot + 8 <= img.mem.size() ? img.rd64(slot) : 0;
                } else if ((y & 0xFFC0001Fu) == 0xF9000000u) {   // str x0, [xG, #imm]
                    if (known[rn]) lit.emplace(known[rn] + ((y >> 10) & 0xFFF) * 8, t);
                    break;
                } else if (rd == 0) {
                    break;
                }
            }
        }
        // Calls with a literal's object in x0..x3, loaded within 8 instructions before.
        struct Seen {
            std::vector<std::string> ids;
            u64 lo = ~0ull, hi = 0;
        };
        std::map<std::pair<u64, u32>, Seen> calls;
        for (u64 a = img.text_off + 32; !lit.empty() && a + 4 <= text_end; a += 4) {
            const u32 w = img.rd32(a);
            if ((w & 0xFC000000u) != 0x94000000u) continue;
            u64 known[32] = {}, obj[32] = {};
            for (u64 c = a - 32; c < a; c += 4) {
                const u32 y = img.rd32(c);
                const u32 rd = y & 31, rn = (y >> 5) & 31;
                if ((y & 0x9F000000u) == 0x90000000u) {
                    known[rd] = page(c, y);
                    obj[rd] = 0;
                } else if ((y & 0xFFC00000u) == 0xF9400000u) {   // ldr xD, [xN, #imm]
                    const u64 slot = known[rn] ? known[rn] + ((y >> 10) & 0xFFF) * 8 : 0;
                    obj[rd] = slot && lit.count(slot) ? slot : 0;
                    known[rd] = slot && !obj[rd] && slot + 8 <= img.mem.size() ? img.rd64(slot) : 0;
                } else if ((y & 0xFFE0FFE0u) == 0xAA0003E0u) {   // mov xD, xM
                    const u32 rm = (y >> 16) & 31;
                    obj[rd] = obj[rm];
                    known[rd] = known[rm];
                } else if ((y & 0x3A000000u) != 0x38000000u || ((y >> 22) & 1)) {   // anything but a store
                    obj[rd] = 0;
                    known[rd] = 0;
                }
                if ((y & 0xFC000000u) == 0x94000000u || (y & 0xFE1F0000u) == 0xD61F0000u) {   // an earlier call
                    for (u32 k = 0; k < 19; ++k) obj[k] = known[k] = 0;
                }
            }
            for (u32 reg = 0; reg < 4; ++reg) {
                if (!obj[reg]) continue;
                Seen& s = calls[{a + static_cast<u64>(branchOffset(w)), reg}];
                s.ids.push_back(lit[obj[reg]]);
                s.lo = std::min(s.lo, a);
                s.hi = std::max(s.hi, a);
            }
        }
        r.log.push_back(std::to_string(lit.size()) + " id-shaped string literals kept in globals");
        // Methods named like an unlock in the runtime's method table win over the most literals (sound names...).
        std::set<u64> named;
        for (const auto& m : managed_names) {
            const std::string l = lower(m.second);
            if ((contains(l, "unlock") || analyzer::achievementWord(l)) && !queryName(m.second)) named.insert(m.first);
        }
        if (!named.empty()) r.log.push_back(std::to_string(named.size()) + " method(s) named like an unlock in the runtime's method table");
        const std::pair<u64, u32>* best = nullptr;
        size_t best_n = 0;
        bool best_named = false;
        for (const auto& c : calls) {
            std::vector<std::string> d = c.second.ids;
            std::sort(d.begin(), d.end());
            d.erase(std::unique(d.begin(), d.end()), d.end());
            const size_t all = xr.sites(c.first.first).size();
            const bool is_named = named.count(c.first.first) > 0;
            if (d.size() < (is_named ? 2u : 5u) || all > c.second.ids.size() * 2 + 4) continue;
            if (!is_named && c.second.hi - c.second.lo < 0x2000) continue;
            if (!named.empty() && !is_named) continue;   // a named unlock exists: only those
            if (d.size() > best_n || (is_named && !best_named)) {
                best_n = d.size();
                best = &c.first;
                best_named = is_named;
            }
        }
        if (best) {
            const std::string what = "the function at main+" + hexOf(best->first) + " (" + std::to_string(best_n) +
                                     " id literals from main in x" + std::to_string(best->second) +
                                     (best_named ? ", named like an unlock" : "") + ")";
            if (usable(best->first, what)) {
                ids.clear();
                for (const auto& t : calls[*best].ids) {
                    if (std::find(ids.begin(), ids.end(), t) == ids.end()) ids.push_back(t);
                }
                Pick p;
                p.kind = 'o';
                p.t.address = best->first;
                p.t.arg_register = best->second;
                p.t.first_instruction = img.rd32(best->first);
                p.t.method = (managedName(best->first).empty() ? "sub_" + hexOf(best->first).substr(2) : managedName(best->first)) +
                             "(id string object)";
                p.rank = static_cast<int>(best_n);
                r.log.push_back("candidate " + what + "; the ids come from main");
                picks.push_back(p);
            }
        }
    }
    // 5. Sony NP Trophy ports (PS3 / Vita / PS4 / PS5), stripped: see sonyTrophy. One target, the best ranked; the
    //    others are logged as fallbacks. Ids are Sony's trophy ids: 0 is the Platinum, which the system awards
    //    itself, so a game passes 1..N; the bits keep that numbering so bit k is the list's trophy k.
    s64 sony_slots = -1;
    if (picks.empty()) {
        const std::vector<SonyPick> sony = sonyTrophy(img, xr, r, usable);
        if (!sony.empty()) {
            const SonyPick& b = sony[0];
            for (size_t k = 1; k < sony.size(); ++k) {
                r.log.push_back("  fallback (not hooked) " + sony[k].t.method + " at main+" + hexOf(sony[k].t.address) + " (w" +
                                std::to_string(sony[k].t.arg_register) + ")");
            }
            Pick p;
            p.kind = 'i';
            p.t = b.t;
            p.rank = b.rank;
            p.max_value = b.hi;
            picks.push_back(p);
            const s64 listed = static_cast<s64>(string_ids.size());
            s64 slots = b.hi >= 0 ? b.hi + 1 : -1;
            if (listed > 0) slots = std::max(slots, listed + 1);   // the list's trophies 1..N, and the Platinum at 0
            if (slots <= 0) slots = 64;
            sony_slots = std::min<s64>(slots, 1024);
            r.log.push_back("Sony trophy id in w" + std::to_string(b.t.arg_register) + " of " + b.t.method + ": " +
                            (b.hi >= 0 ? "ids " + std::to_string(b.lo) + ".." + std::to_string(b.hi) + " seen (" + b.how + ")"
                                       : std::string("no id seen in the code")) +
                            (listed > 0 ? ", " + std::to_string(listed) + " in the list" : std::string()) + ": " +
                            std::to_string(sony_slots) + " slots (TROPHY_0.." + std::to_string(sony_slots - 1) + ")");
            r.log.push_back(b.lo >= 1 ? "Sony trophy ids start at " + std::to_string(b.lo) +
                                            ": id 0 is never passed, it is the Platinum (the system awards it); "
                                            "TROPHY_1..N follow the PSN / Vita list order"
                                      : b.lo == 0 ? std::string("Sony trophy id 0 is passed: 0-based ids (no Platinum slot)")
                                                  : std::string("Sony trophy ids unknown: TROPHY_0 is id 0 (the Platinum on PSN / Vita lists)"));
        }
    }
    if (picks.empty()) {
        r.why = "no function that unlocks by number or by name was found (no exported symbol, no id passed as a string, "
                "no script command that unlocks, no id literals from main, no Sony trophy unlock)";
        return r;
    }
    std::stable_sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.rank > b.rank; });
    const char kind = picks[0].kind;
    picks.erase(std::remove_if(picks.begin(), picks.end(), [&](const Pick& p) { return p.kind != kind; }),
                picks.end());
    if (picks.size() > kMaxHooks) picks.resize(kMaxHooks);
    const bool by_name = kind != 'i';
    bool trophy_command = false;
    if (!by_name && sony_slots < 0 && picks[0].trophy_command) {
        // "Trophy" is PlayStation's word: a port's TROPHY_REQUEST(n) passes the PSN trophy number (Persona 5 Royal).
        // The scripts hold the numbers, so their range isn't known: the default slots, named by the PSN list's numbers.
        trophy_command = true;
        sony_slots = std::min<s64>(std::max<s64>(64, static_cast<s64>(string_ids.size()) + 1), 1024);
        r.log.push_back("script command named for trophies: its numbers are PlayStation trophy ids (range not in main: " +
                        std::to_string(sony_slots) + " slots)");
    }
    if (by_name && ids.empty()) {
        r.why = picks[0].t.method + " unlocks by name, but no names are known: add its PC list (tools/fetch_steam.py)";
        return r;
    }

    u64 want = by_name ? ids.size() : 64;
    if (sony_slots > 0) {
        want = static_cast<u64>(sony_slots);
    } else if (!by_name) {
        s64 top = static_cast<s64>(string_ids.size()) - 1;
        for (const auto& p : picks) top = std::max(top, p.max_value);
        want = static_cast<u64>(std::min<s64>(std::max<s64>(top + 1, 64), 1024));
    }
    const RamPlan ram = planRam(img.end, img.mapped, by_name, want);
    r.counter = ram.counter;
    r.bits = ram.bits;
    if (!ram.note.empty()) r.log.push_back(ram.note);
    const u64 room = ram.room_bits;
    u32 nbits = 0;
    if (by_name) {
        if (ids.size() > room) {
            r.log.push_back("only " + std::to_string(room) + " of " + std::to_string(ids.size()) + " names fit in the free memory after .bss");
            ids.resize(static_cast<size_t>(room));
        }
        nbits = static_cast<u32>(ids.size());
    } else {
        s64 top = static_cast<s64>(string_ids.size()) - 1;   // a PC list's size, the constants callers pass
        for (const auto& p : picks) top = std::max(top, p.max_value);
        nbits = static_cast<u32>(std::min<s64>(std::max<s64>(top + 1, 64), 1024));
        if (sony_slots > 0) nbits = static_cast<u32>(sony_slots);
        if (nbits > room) r.log.push_back("only " + std::to_string(room) + " of " + std::to_string(nbits) + " ids fit in the free memory after .bss");
        nbits = static_cast<u32>(std::min<u64>(nbits, room));
    }
    if (nbits == 0 || !ramCheck(r, img.mapped, nbits, by_name)) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    std::vector<u32> table;
    for (const auto& s : ids) table.push_back(picks[0].kind == 'w' || picks[0].kind == 'o' ? stringHash(s) : bytesHash(s));
    std::vector<Target> targets;
    for (const auto& p : picks) targets.push_back(p.t);
    const std::vector<Region> regions = codeRegions(img, std::vector<GmFunc>(), targets.size() * (64 * 4 + table.size() * 4), r.log);
    size_t fit = 0;
    placeHooks(r, targets, regions, [&](size_t i, u64 cave, u64 report) {
        const Target& t = targets[i];
        if (picks[i].kind == 'o')
            return stringCaveCode(cave, r.counter, r.bits, t.arg_register, table, t.first_instruction, t.address + 4, -1, -1, report);
        return by_name ? cstrCaveCode(cave, r.counter, r.bits, t.arg_register, picks[i].kind == 'w', table, t.first_instruction, t.address + 4,
                                      report)
                       : caveCode(cave, r.counter, r.bits, t.arg_register, nbits, t.first_instruction, t.address + 4, report);
    }, fit);
    if (!fit) {
        r.why = "no free space after .text for the hook code";
        return r;
    }
    r.by_name = by_name;
    if (by_name) {
        r.enum_name = picks[0].kind == 'o' ? "names (string object)" : picks[0].kind == 'w' ? "names (UTF-16 string)" : "names (C string)";
        for (size_t i = 0; i < ids.size(); ++i) r.achievements.push_back(Achievement{ids[i], static_cast<s64>(i), "", "", false});
    } else {
        r.enum_name = trophy_command ? "numbers (Sony trophy id, script command)" : sony_slots > 0 ? "numbers (Sony trophy id)" : "numbers";
        for (u32 v = 0; v < nbits; ++v) {
            char b[24];
            std::snprintf(b, sizeof(b), sony_slots > 0 ? "TROPHY_%u" : "ACHIEVEMENT_%u", v);
            r.achievements.push_back(Achievement{b, static_cast<s64>(v), "", "", false});
        }
    }
    r.log.push_back("hooked " + std::to_string(fit) + " function(s), " + std::to_string(r.achievements.size()) + " achievements; counter at main+" +
                    hexOf(r.counter) + ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

// The hook's part of a TrophyNX list. Generated achievements carry "_source": kHookSource; a memory rule for an
// achievement the list already had (with its own rule: TrophyNX takes one rule per achievement) is kept beside
// it as "_hook_rule" (TrophyNX 0.38.1+ reads it: either rule unlocks); "_trophyscout_hook" at the top says what was added. Uninstalling
// removes exactly these.
static const char* const kHookSource = "trophyscout-hook";

static std::string matchKey(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') o += static_cast<char>(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) o += c;
    }
    return o;
}

static json::Value hookRule(const Result& r, const Achievement& a) {
    char addr[64], mask[16];
    std::snprintf(addr, sizeof(addr), "main+%llX", static_cast<unsigned long long>(r.bits + static_cast<u64>(a.value) / 8));
    std::snprintf(mask, sizeof(mask), "0x%X", 1u << (a.value % 8));
    json::Value rule = json::Value::object();
    rule.set("type", json::Value::str("memory"));
    rule.set("value_type", json::Value::str("u8"));
    rule.set("cmp", json::Value::str("&"));
    rule.set("target", json::Value::str(mask));
    json::Value builds = json::Value::object();
    builds.set(r.build_id, json::Value::str(addr));
    rule.set("builds", builds);
    return rule;
}

// Takes the hook's additions out of a list. Returns true if the list was made by the hook alone.
static bool removeHookPart(json::Value& root) {
    bool created = false;
    if (const json::Value* meta = root.get("_trophyscout_hook")) {
        const json::Value* c = meta->get("created_list");
        created = c && c->type == json::Value::Bool && c->b;
    }
    root.erase("_trophyscout_hook");
    if (json::Value* achs = root.get("achievements")) {
        if (achs->isArray()) {
            std::vector<json::Value> keep;
            for (auto& a : achs->items) {
                if (a.text("_source") == kHookSource) continue;
                a.erase("_hook_rule");
                a.erase("_hook_alt_rules");
                if (const json::Value* f = a.get("_hook_filled")) {   // had no rule: back to none
                    if (f->type == json::Value::Bool && f->b) a.erase("rule");
                    a.erase("_hook_filled");
                }
                keep.push_back(a);
            }
            achs->items.swap(keep);
        }
    }
    return created;
}

bool mergeList(const std::string& existing, const Result& r, const std::string& title_id, const std::string& game_name,
               std::string& out, MergeStats& st, std::string& why) {
    st = MergeStats();
    json::Value root;
    bool created = existing.find_first_not_of(" \t\r\n") == std::string::npos;
    if (created) {
        root = json::Value::object();
        root.set("title_id", json::Value::str(title_id));
        root.set("name", json::Value::str(game_name));
    } else {
        if (!json::parse(existing, root, why) || !root.isObject()) {
            why = "the existing TrophyNX list isn't valid JSON (" + (why.empty() ? std::string("not an object") : why) +
                  "): left as it is";
            return false;
        }
        created = removeHookPart(root);   // an earlier install of the hook: replaced, not added twice
    }
    json::Value* achs = root.get("achievements");
    if (!achs) achs = &root.set("achievements", json::Value::array());
    if (!achs->isArray()) {
        why = "the existing TrophyNX list's \"achievements\" isn't a list: left as it is";
        return false;
    }
    st.kept = achs->items.size();

    std::vector<std::string> ids;
    for (const auto& a : achs->items) ids.push_back(a.text("id"));
    std::vector<json::Value> added;
    // By name with a PC list: TrophyNX gets the list's achievements, not every name the hook knows (game literals,
    // ids found in main, C# names: Heavenly Bodies had 158 for 25). A name that matched nothing keeps its bit.
    // Two names for one achievement (complete_sunlight, SteamAchievement.CompleteSunlight): TrophyNX can't read
    // "this bit or that one", so the first name's rule counts (the PC list's ids come first, and every unlock so
    // far came from those); the others go in "_hook_alt_rules", which TrophyNX doesn't read.
    bool only_listed = false;
    if (r.by_name) {
        for (const Achievement& a : r.achievements) only_listed = only_listed || (!a.display.empty() && a.name.rfind("probe_", 0) != 0);
    }
    std::map<std::string, json::Value*> by_display;   // matchKey(display) -> its entry, in the list or added
    std::map<std::string, size_t> added_display;      // matchKey(display) -> index in `added`
    auto addAlt = [&](json::Value& e, const Achievement& a) {
        json::Value* alts = e.get("_hook_alt_rules");
        if (!alts || !alts->isArray()) alts = &e.set("_hook_alt_rules", json::Value::array());
        json::Value alt = hookRule(r, a);
        alt.set("_name", json::Value::str(a.name));
        alts->items.push_back(alt);
        ++st.alt;
    };
    for (const Achievement& a : r.achievements) {
        if (a.name.rfind("probe_", 0) == 0) continue;   // events file lines kept for "check the running game" only
        const std::string pretty = a.display.empty() ? analyzer::prettyAchievementName(a.name) : a.display;
        const std::string slug = analyzer::slugify(a.name);
        const std::string dkey = only_listed && !a.display.empty() ? matchKey(a.display) : std::string();
        if (!dkey.empty()) {
            const auto ad = added_display.find(dkey);
            if (ad != added_display.end()) {
                addAlt(added[ad->second], a);
                continue;
            }
            const auto bd = by_display.find(dkey);
            if (bd != by_display.end()) {
                addAlt(*bd->second, a);
                continue;
            }
        }
        // The same achievement in the list: same id, or same name (lists usually take the PC names), or the list's
        // "steam" API name is the hook's id (lists made from Steam; TrophyNX's layerHookDef matches the same way).
        json::Value* same = nullptr;
        for (auto& e : achs->items) {
            const std::string steam = matchKey(e.text("steam"));
            if (e.text("id") == slug || (!matchKey(e.text("name")).empty() && matchKey(e.text("name")) == matchKey(pretty)) ||
                (!a.display.empty() && matchKey(e.text("id")) == matchKey(a.name)) ||
                (!steam.empty() && steam == matchKey(a.name))) {
                same = &e;
                break;
            }
        }
        if (same) {
            if (!dkey.empty()) by_display[dkey] = same;
            json::Value* rule = same->get("rule");
            if (!rule || !rule->isObject()) {   // no rule TrophyNX can use: the hook's becomes it
                same->set("rule", hookRule(r, a));
                same->set("_hook_filled", json::Value::boolean(true));
                ++st.filled;
            } else {
                same->set("_hook_rule", hookRule(r, a));
                ++st.beside;
            }
            continue;
        }
        if (only_listed && a.display.empty()) {
            ++st.left_out;
            continue;
        }
        std::string id = slug;
        for (int n = 2; std::find(ids.begin(), ids.end(), id) != ids.end(); ++n) id = slug + "_" + std::to_string(n);
        ids.push_back(id);
        json::Value e = json::Value::object();
        e.set("id", json::Value::str(id));
        e.set("name", json::Value::str(pretty));
        e.set("desc", json::Value::str(a.desc));
        e.set("points", json::Value::num("10"));
        if (a.hidden) e.set("hidden", json::Value::boolean(true));
        e.set("rule", hookRule(r, a));
        e.set("_source", json::Value::str(kHookSource));
        e.set("_enum_value", json::Value::num(std::to_string(a.value)));
        if (!dkey.empty()) added_display[dkey] = added.size();
        added.push_back(e);
        ++st.added;
    }
    for (auto& e : added) achs->items.push_back(e);

    json::Value meta = json::Value::object();
    meta.set("note", json::Value::str("Added by TrophyScout's unlock hook: needs atmosphere/exefs_patches/TrophyScout_" + title_id +
                                      "/" + r.build_id_full + ".ips (same game version) and Atmosphere's cheat service on. "
                                      "Uninstalling the hook removes what has \"_source\": \"" + kHookSource + "\", the "
                                      "\"_hook_rule\" fields and the rules marked \"_hook_filled\", nothing else."));
    meta.set("build", json::Value::str(r.build_id_full));
    meta.set("created_list", json::Value::boolean(created));
    meta.set("enum", json::Value::str(r.enum_name));
    json::Value hooks = json::Value::array();
    for (const auto& h : r.hooks) hooks.items.push_back(json::Value::str(h.method));
    meta.set("hooks", hooks);
    char counter[64];
    std::snprintf(counter, sizeof(counter), "main+%llX", static_cast<unsigned long long>(r.counter));
    meta.set("calls_counter", json::Value::str(std::string(counter) + " (u32: how often the game called a hooked method)"));
    root.set("_trophyscout_hook", meta);
    out = json::write(root);
    return true;
}

bool unmergeList(const std::string& existing, std::string& out, bool& remove_file, std::string& why) {
    remove_file = false;
    json::Value root;
    if (!json::parse(existing, root, why) || !root.isObject()) {
        why = "the TrophyNX list isn't valid JSON: left as it is";
        return false;
    }
    remove_file = removeHookPart(root);
    out = json::write(root);
    return true;
}

std::string trophyList(const Result& r, const std::string& title_id, const std::string& game_name) {
    std::string out, why;
    MergeStats st;
    mergeList("", r, title_id, game_name, out, st, why);
    return out;
}

// An events file with only probe_ lines: nothing for TrophyNX, so its own list for the game stays.
static bool probesOnly(const Result& r) {
    for (const auto& a : r.achievements) {
        if (a.name.rfind("probe_", 0) != 0) return false;
    }
    return true;
}

bool writeFiles(const Result& r, const std::string& dir, const std::string& title_id, const std::string& game_name,
                std::string& why, bool with_readme, bool with_list) {
    const std::string patch_dir = dir + "/atmosphere/exefs_patches/TrophyScout_" + title_id;
    const std::string list_dir = dir + "/switch/TrophyNX/games";
    if (!mkdirs(patch_dir) || !mkdirs(list_dir)) {
        why = "can't create " + dir;
        return false;
    }
    const std::string list = trophyList(r, title_id, game_name);
    std::string readme;
    readme += "Unlock hook for " + game_name + " (" + title_id + "), made by TrophyScout\n\n";
    readme += "Only for this exact version of the game: build " + r.build_id_full + ".\n";
    readme += "After a game update, make it again (the update changes the build).\n\n";
    if (r.record) {
        readme += "RECORDING hook (to find which events an action runs, not to unlock anything): each of the\n";
        readme += std::to_string(r.hooks.size()) + " hooked functions counts its runs in the u8 at main+" + hexOf(r.bits) +
                  " + its index. On the console: press - on the game list\n(the running game's check) to take a snapshot; "
                  "check again after doing nothing for a few seconds, then after the action.\nThe events that ran only "
                  "during the action are listed. Uninstall it when done (Hook tab, Y twice).\n\n";
    }
    readme += "What it does: when the game unlocks an achievement it calls";
    for (const auto& h : r.hooks) readme += "\n  " + h.method;
    readme += r.by_name ? "\nwith the achievement's name. The patch makes that call look the name up in a table of the\n"
                          "achievements' names (from the PC list) and set its bit"
                        : "\nwith the achievement's " + r.enum_name + " value. The patch makes that call first set one bit";
    if (r.by_name) readme += "\n(the hash of the last name seen is at " + hexOf(r.counter + 4) + ": a name not in the list sets no bit)";
    readme += "\n";
    readme += "in main's free memory; TrophyNX's live module reads the bit and unlocks the achievement.\n";
    if (!r.reenabled.empty()) {
        readme += "The Switch version swapped its achievement checks for empty ones; the patch sends those back to the\n"
                  "real checks of the class they replace: " + r.reenabled + "\n";
    }
    if (r.resync.empty()) {
        readme += "Only unlocks from now on are seen, not the ones earned before the patch.\n\n";
    } else {
        readme += "Achievements earned before the patch: the game's own resync, which the Switch version never calls,\n"
                  "is called by the patch once the save has loaded, and resends them through the same calls:\n  " +
                  r.resync + "\n\n";
    }
    readme += "Install: copy the atmosphere and switch folders of this folder to the root of the SD card,\n";
    readme += "make sure Atmosphere's cheats are on (TrophyNX reads memory through them), restart the game.\n";
    readme += "Uninstall: delete sdmc:/atmosphere/exefs_patches/TrophyScout_" + title_id + "\n";
    readme += "The list here is the hook's alone. On the console, installing from the Hook tab adds it to TrophyNX's\n"
              "own list for the game instead (its save rules stay; uninstalling takes out only what the hook added).\n\n";
    readme += "Check: the u32 at " + hexOf(r.counter) + " in main (EdiZon / Breeze) counts the hooked calls.\n\n";
    readme += "How it was found:\n";
    for (const auto& l : r.log) readme += "  " + l + "\n";
    const std::string info = infoText(r);
    // hook.txt only in the package (install() writes to the SD card's root without the README).
    if ((with_readme && !writeFile(dir + "/hook.txt", info.data(), info.size())) ||
        !writeFile(patch_dir + "/" + r.build_id_full + ".ips", r.ips.data(), r.ips.size()) ||
        (with_list && !probesOnly(r) && !writeFile(list_dir + "/" + title_id + ".json", list.data(), list.size())) ||
        (with_readme && !writeFile(dir + "/README.txt", readme.data(), readme.size()))) {
        why = "can't write the hook files in " + dir;
        return false;
    }
    return true;
}

void setDirectReport(bool on) { g_direct_report = on; }
bool directReport() { return g_direct_report; }

bool hasReport(const Result& r) {
    for (const auto& l : r.log)
        if (l.rfind("direct report:", 0) == 0) return true;
    return false;
}

std::string infoText(const Result& r) {
    std::string o = "# TrophyScout hook (read by \"check the running game\": - on the game list)\n";
    o += "build " + r.build_id_full + "\n";
    o += "counter " + hexOf(r.counter) + "\n";
    o += "bits " + hexOf(r.bits) + "\n";
    o += std::string("by_name ") + (r.by_name ? "1" : "0") + "\n";
    if (r.record) o += "record 1\n";
    if (!r.record) o += std::string("report ") + (hasReport(r) ? "1" : "0") + "\n";
    if (r.report_status && hasReport(r)) o += "report_status " + hexOf(r.report_status) + "\nreport_latch 1\n";
    if (r.resync_state && !r.resync.empty()) o += "resync " + hexOf(r.resync_state) + " " + r.resync + "\n";
    for (const auto& h : r.hooks) {
        const u32 branch = r.engine == "level5" ? level5::armB(h.address, h.cave)   // 32-bit main: an A32 b
                           : 0x14000000u | (static_cast<u32>((static_cast<s64>(h.cave) - static_cast<s64>(h.address)) / 4) & 0x3FFFFFFu);
        o += "hook " + hexOf(h.address) + " " + hexOf(branch) + " " + h.method + "\n";
    }
    // Per hook, for the next build (hook::retarget): the masked code at its entry, then who it is.
    for (size_t i = 0; i < r.hooks.size() && i < r.signatures.size(); ++i) {
        if (r.signatures[i].empty()) continue;
        o += "sig " + hexOf(r.hooks[i].address) + " " + r.signatures[i] + " " + (r.engine.empty() ? "-" : r.engine) + " " +
             r.hooks[i].method + "\n";
    }
    for (const auto& a : r.achievements) {
        o += "ach " + std::to_string(a.value) + " " + a.name + "\t" + a.display + "\n";
    }
    return o;
}

static bool unhexBytes(const std::string& t, std::vector<u8>& out) {
    out.clear();
    if (t.size() % 2) return false;
    for (size_t i = 0; i < t.size(); i += 2) {
        auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
        const int h = nib(t[i]), l = nib(t[i + 1]);
        if (h < 0 || l < 0) return false;
        out.push_back(static_cast<u8>(h << 4 | l));
    }
    return true;
}

bool parseInfo(const std::string& text, Info& out, std::string& why) {
    out = Info();
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t sp = line.find(' ');
        const std::string key = line.substr(0, sp), rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
        if (key == "build") out.build = rest;
        else if (key == "counter") out.counter = std::strtoull(rest.c_str(), nullptr, 0);
        else if (key == "bits") out.bits = std::strtoull(rest.c_str(), nullptr, 0);
        else if (key == "by_name") out.by_name = rest == "1";
        else if (key == "record") out.record = rest == "1";
        else if (key == "report") out.report = rest == "1" ? 1 : 0;
        else if (key == "report_status") out.report_status = std::strtoull(rest.c_str(), nullptr, 0);
        else if (key == "report_latch") out.report_latch = rest == "1";
        else if (key == "resync") {
            char* end = nullptr;
            out.resync_state = std::strtoull(rest.c_str(), &end, 0);
            out.resync = *end == ' ' ? std::string(end + 1) : std::string(end);
        } else if (key == "sig") {
            // sig <address> <bytes hex> <mask hex> <engine> <identity...>
            Info::Sig g;
            size_t p = 0;
            auto word = [&]() {
                const size_t e = rest.find(' ', p);
                std::string w = rest.substr(p, e == std::string::npos ? std::string::npos : e - p);
                p = e == std::string::npos ? rest.size() : e + 1;
                return w;
            };
            g.address = std::strtoull(word().c_str(), nullptr, 0);
            const std::string b = word(), m = word();
            g.engine = word();
            if (g.engine == "-") g.engine.clear();
            g.identity = rest.substr(p);
            if (unhexBytes(b, g.bytes) && unhexBytes(m, g.mask) && g.bytes.size() == g.mask.size()) out.sigs.push_back(g);
        }
        else if (key == "hook") {
            char* end = nullptr;
            const u64 addr = std::strtoull(rest.c_str(), &end, 0);
            const u32 branch = static_cast<u32>(std::strtoul(end, &end, 0));
            out.hooks.emplace_back(addr, branch);
            out.methods.push_back(*end == ' ' ? std::string(end + 1) : std::string(end));
        } else if (key == "ach") {
            const size_t sp2 = rest.find(' ');
            if (sp2 == std::string::npos) continue;
            Achievement a;
            a.value = std::strtoll(rest.substr(0, sp2).c_str(), nullptr, 10);
            const std::string names = rest.substr(sp2 + 1);
            const size_t tab = names.find('\t');
            a.name = names.substr(0, tab);
            if (tab != std::string::npos) a.display = names.substr(tab + 1);
            out.achievements.push_back(a);
        }
    }
    if (out.build.empty() || !out.counter || !out.bits || out.hooks.empty()) {
        why = "hook.txt is incomplete";
        return false;
    }
    return true;
}

namespace {

std::string patchPath(const Result& r, const std::string& root, const std::string& title_id) {
    return root + "/atmosphere/exefs_patches/TrophyScout_" + title_id + "/" + r.build_id_full + ".ips";
}

// Where versions before 0.6.0 (named GameUnlockNX) installed the patch.
std::string legacyDir(const std::string& root, const std::string& title_id) {
    return root + "/atmosphere/exefs_patches/GameUnlockNX_" + title_id;
}

bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// A whole TrophyNX list written by versions before 0.15 (it replaced the game's list, kept as .json.bak).
bool legacyList(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[1024];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    buf[n] = 0;
    return std::strstr(buf, "TrophyScout unlock hook") != nullptr || std::strstr(buf, "GameUnlockNX unlock hook") != nullptr;
}

bool readText(const std::string& path, std::string& out) {
    out.clear();
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[16384];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) out.append(buf, n);
    std::fclose(fp);
    return true;
}

// Deletes a patch installed under the old name, so the game isn't patched twice.
void removeLegacy(const Result& r, const std::string& root, const std::string& title_id) {
    std::remove((legacyDir(root, title_id) + "/" + r.build_id_full + ".ips").c_str());
    rmdir(legacyDir(root, title_id).c_str());   // only if empty
}

} // namespace

// This exact patch (another hook for the same build, e.g. events vs recording, has the same file name).
static bool samePatch(const std::string& path, const std::vector<u8>& ips) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::vector<u8> have;
    u8 buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) have.insert(have.end(), buf, buf + n);
    std::fclose(fp);
    return have == ips;
}

bool installed(const Result& r, const std::string& root, const std::string& title_id) {
    return samePatch(patchPath(r, root, title_id), r.ips) ||
           samePatch(legacyDir(root, title_id) + "/" + r.build_id_full + ".ips", r.ips);
}

bool install(const Result& r, const std::string& root, const std::string& title_id, const std::string& game_name,
             std::string& why, MergeStats* stats) {
    const std::string list = root + "/switch/TrophyNX/games/" + title_id + ".json";
    const std::string bak = list + ".bak";
    std::string merged;
    MergeStats st;
    if (!probesOnly(r)) {
        // What to add to: the game's list; for a whole list from before 0.15, the original it replaced.
        std::string existing;
        if (exists(list) && legacyList(list)) {
            if (exists(bak)) readText(bak, existing);
        } else if (exists(list)) {
            if (!readText(list, existing)) {
                why = "can't read " + list;
                return false;
            }
            // Safety copy of the list as it was (it may hold an earlier install of the hook: removed on merge).
            if (!writeFile(bak, existing.data(), existing.size())) {
                why = "can't keep a copy of the existing list as " + bak;
                return false;
            }
        }
        if (!mergeList(existing, r, title_id, game_name, merged, st, why)) return false;
    }
    if (!writeFiles(r, root, title_id, game_name, why, false, false)) return false;
    if (!probesOnly(r)) {
        if (!mkdirs(root + "/switch/TrophyNX/games") || !writeFile(list, merged.data(), merged.size())) {
            why = "can't write " + list;
            return false;
        }
    }
    if (stats) *stats = st;
    removeLegacy(r, root, title_id);
    return true;
}

bool uninstall(const Result& r, const std::string& root, const std::string& title_id, std::string& why) {
    const std::string patch = patchPath(r, root, title_id);
    if (exists(patch) && std::remove(patch.c_str()) != 0) {
        why = "can't delete " + patch;
        return false;
    }
    rmdir((root + "/atmosphere/exefs_patches/TrophyScout_" + title_id).c_str());   // only if empty
    removeLegacy(r, root, title_id);
    const std::string list = root + "/switch/TrophyNX/games/" + title_id + ".json";
    const std::string bak = list + ".bak";
    if (legacyList(list)) {
        std::remove(list.c_str());   // before 0.15 the list was the hook's alone: the original comes back
        if (exists(bak)) std::rename(bak.c_str(), list.c_str());
        return true;
    }
    std::string text;
    if (!exists(list) || !readText(list, text) || text.find("_trophyscout_hook") == std::string::npos) return true;
    std::string out;
    bool remove_file = false;
    if (!unmergeList(text, out, remove_file, why)) return false;
    if (remove_file) {
        std::remove(list.c_str());
    } else if (!writeFile(list, out.data(), out.size())) {
        why = "can't write " + list;
        return false;
    }
    return true;
}

// ---- structural check of a finished patch, and code facts for ranking ------------------------------------------

namespace {

bool isB(u32 w) { return (w & 0xFC000000u) == 0x14000000u; }
bool isBl(u32 w) { return (w & 0xFC000000u) == 0x94000000u; }
u64 branchTarget(u32 w, u64 at) { return static_cast<u64>(static_cast<s64>(at) + branchOffset(w)); }
bool isRet(u32 w) { return (w & 0xFFFFFC1Fu) == 0xD65F0000u; }
bool isBr(u32 w) { return (w & 0xFFFFFC1Fu) == 0xD61F0000u; }

} // namespace

// ---- update-resilient signatures (hook.txt "sig" lines) and retargeting ----------------------------------------

u32 signatureMask(u32 w, u32 page_regs) {
    if ((w & 0x1F000000u) == 0x10000000u) return 0x9F00001Fu;                     // adr / adrp: immlo, immhi
    if ((w & 0x7C000000u) == 0x14000000u) return 0xFC000000u;                     // b / bl: imm26
    if ((w & 0xFF000010u) == 0x54000000u) return 0xFF00001Fu;                     // b.cond: imm19
    if ((w & 0x7E000000u) == 0x34000000u) return 0xFF00001Fu;                     // cbz / cbnz: imm19
    if ((w & 0x7E000000u) == 0x36000000u) return 0xFFF8001Fu;                     // tbz / tbnz: imm14
    if ((w & 0x3B000000u) == 0x18000000u) return 0xFF00001Fu;                     // ldr (literal), prfm: imm19
    const u32 rn = (w >> 5) & 31;
    const bool paged = rn != 31 && (page_regs >> rn & 1);
    if (paged && (w & 0x7F800000u) == 0x11000000u) return 0xFFC003FFu;            // add wD/xD, xPage, #:lo12:
    if (paged && (w & 0x3B000000u) == 0x39000000u) return 0xFFC003FFu;            // ldr / str [xPage, #:lo12:]
    return 0xFFFFFFFFu;
}

bool signatureAt(const std::vector<u8>& mem, u64 at, u64 text_lo, u64 text_hi, std::vector<u8>& bytes, std::vector<u8>& mask) {
    bytes.clear();
    mask.clear();
    if (at < text_lo || at + 4 > text_hi || at % 4) return false;
    u32 page_regs = 0;   // registers an adrp in the window set: their :lo12: users move with the data
    for (u32 k = 0; k < kSignatureWords && at + 4ull * k + 4 <= text_hi && at + 4ull * k + 4 <= mem.size(); ++k) {
        u32 w;
        std::memcpy(&w, &mem[at + 4ull * k], 4);
        const u32 m = signatureMask(w, page_regs);
        if ((w & 0x9F000000u) == 0x90000000u) page_regs |= 1u << (w & 31);
        for (int b = 0; b < 4; ++b) {
            bytes.push_back(static_cast<u8>((w & m) >> (8 * b)));
            mask.push_back(static_cast<u8>(m >> (8 * b)));
        }
    }
    return bytes.size() >= 16;
}

static std::string hexBytes(const std::vector<u8>& v) {
    static const char* d = "0123456789ABCDEF";
    std::string o;
    for (u8 b : v) o += d[b >> 4], o += d[b & 15];
    return o;
}


static void signHooks(const std::vector<u8>& mem, u64 text_lo, u64 text_hi, Result& r) {
    r.signatures.clear();
    if (r.record) return;   // recording hooks: thousands, and a diagnostic, not a target to carry over
    for (const auto& h : r.hooks) {
        std::vector<u8> b, m;
        r.signatures.push_back(signatureAt(mem, h.address, text_lo, text_hi, b, m) ? hexBytes(b) + " " + hexBytes(m) : std::string());
    }
}

std::vector<Retarget> retargetImage(const std::vector<u8>& mem, u64 text_off, u64 text_size, const Info& old) {
    std::vector<Retarget> out;
    const u64 lo = text_off, hi = std::min<u64>(text_off + text_size, mem.size());
    for (const auto& s : old.sigs) {
        Retarget t;
        t.old_address = s.address;
        t.engine = s.engine;
        t.identity = s.identity;
        const size_t n = std::min(s.bytes.size(), s.mask.size()) / 4;
        if (n < 4) {
            t.status = "no signature";
            out.push_back(t);
            continue;
        }
        std::vector<u32> want(n), mask(n);
        for (size_t k = 0; k < n; ++k) {
            std::memcpy(&want[k], &s.bytes[4 * k], 4);
            std::memcpy(&mask[k], &s.mask[4 * k], 4);
        }
        for (u64 a = lo; a + 4 * n <= hi; a += 4) {
            u32 w;
            std::memcpy(&w, &mem[a], 4);
            if ((w & mask[0]) != want[0]) continue;
            size_t k = 1;
            for (; k < n; ++k) {
                std::memcpy(&w, &mem[a + 4 * k], 4);
                if ((w & mask[k]) != want[k]) break;
            }
            if (k < n) continue;
            ++t.matches;
            if (t.found.size() < 8) t.found.push_back(a);
        }
        t.status = t.matches == 0 ? "missing" : t.matches > 1 ? "ambiguous" : t.found[0] == s.address ? "same" : "moved";
        out.push_back(t);
    }
    return out;
}

bool retarget(const std::string& new_main_nso, const Info& old, std::vector<Retarget>& out, std::string& why) {
    out.clear();
    if (old.sigs.empty()) {
        why = "the old hook.txt has no signatures (written before 0.16.7, or a recording hook): make the hook again";
        return false;
    }
    Image img;
    if (!loadImage(new_main_nso, img, why)) return false;
    out = retargetImage(img.mem, img.text_off, img.text_size, old);
    return true;
}

std::string retargetLine(const Retarget& t) {
    std::string o = t.status + " " + hexOf(t.old_address);
    if (t.status == "same" || t.status == "moved") o += " -> " + hexOf(t.found[0]);
    if (t.status == "ambiguous") {
        o += " -> " + std::to_string(t.matches) + " matches:";
        for (u64 a : t.found) o += " " + hexOf(a);
        if (t.matches > t.found.size()) o += " ...";
        o += " (not guessed)";
    }
    if (t.status == "missing") o += " -> no match in the new main (the function changed: not guessed)";
    if (!t.identity.empty()) o += "  " + (t.engine.empty() ? std::string() : t.engine + " ") + t.identity;
    return o;
}

bool verifyImage(const std::vector<u8>& mem, u64 text_off, u64 text_size, u64 ro_off, u64 end, u64 mapped, Result& r,
                 std::vector<std::string>& problems) {
    problems.clear();
    if (!r.ok || r.hooks.empty()) return true;
    const u64 code_lo = text_off, code_hi = ro_off > text_off + text_size ? ro_off : text_off + text_size;
    auto rd = [&](const std::vector<u8>& m, u64 at) -> u32 {
        if (at + 4 > m.size()) return 0;
        u32 v;
        std::memcpy(&v, &m[at], 4);
        return v;
    };
    // 1. The IPS32 file: "IPS32", records {u32 BE offset (NSO header included), u16 BE size, bytes}, "EEOF".
    const std::vector<u8>& ips = r.ips;
    if (ips.size() < 9 || std::memcmp(ips.data(), "IPS32", 5) != 0) {
        problems.push_back("not an IPS32 patch");
        return false;
    }
    struct Rec {
        u64 at;
        std::vector<u8> bytes;
    };
    std::vector<Rec> recs;
    size_t p = 5;
    bool eof = false;
    while (p + 4 <= ips.size()) {
        if (std::memcmp(&ips[p], "EEOF", 4) == 0 && p + 4 == ips.size()) {
            eof = true;
            break;
        }
        if (p + 6 > ips.size()) break;
        const u64 off = (static_cast<u64>(ips[p]) << 24) | (static_cast<u64>(ips[p + 1]) << 16) |
                        (static_cast<u64>(ips[p + 2]) << 8) | ips[p + 3];
        const size_t n = (static_cast<size_t>(ips[p + 4]) << 8) | ips[p + 5];
        p += 6;
        if (n == 0 || p + n > ips.size() || off < 0x100) {
            problems.push_back("malformed IPS record at byte " + std::to_string(p - 6));
            return false;
        }
        recs.push_back({off - 0x100, std::vector<u8>(ips.begin() + static_cast<long>(p), ips.begin() + static_cast<long>(p + n))});
        p += n;
    }
    if (!eof) {
        problems.push_back("IPS patch has no EEOF end marker");
        return false;
    }
    // 2. Every record in the code segment; overlapping records must agree.
    std::vector<u8> patched(mem.begin(), mem.begin() + static_cast<long>(std::min<u64>(mem.size(), code_hi)));
    if (patched.size() < code_hi) patched.resize(code_hi, 0);
    std::vector<std::pair<u64, u64>> spans;
    for (const Rec& x : recs) {
        if (x.at < code_lo || x.at + x.bytes.size() > code_hi) {
            problems.push_back("record at " + hexOf(x.at) + " (" + std::to_string(x.bytes.size()) + " bytes) is outside main's code (" +
                               hexOf(code_lo) + "-" + hexOf(code_hi) + ")");
            continue;
        }
        if (x.at % 4) problems.push_back("record at " + hexOf(x.at) + " is not instruction-aligned");
        for (const auto& s : spans) {
            if (x.at < s.second && s.first < x.at + x.bytes.size()) {
                const u64 lo = std::max(x.at, s.first), hi = std::min<u64>(x.at + x.bytes.size(), s.second);
                if (std::memcmp(&patched[lo], &x.bytes[lo - x.at], hi - lo) != 0) {
                    problems.push_back("records at " + hexOf(s.first) + " and " + hexOf(x.at) + " overlap with different bytes");
                }
            }
        }
        spans.emplace_back(x.at, x.at + x.bytes.size());
        std::memcpy(&patched[x.at], x.bytes.data(), x.bytes.size());
    }
    // Every patched unconditional branch / call lands in code.
    for (const Rec& x : recs) {
        for (size_t k = 0; k + 4 <= x.bytes.size(); k += 4) {
            const u64 at = x.at + k;
            const u32 w = rd(patched, at);
            if ((isB(w) || isBl(w)) && x.bytes.size() == 4) {
                const u64 t = branchTarget(w, at);
                if (t < code_lo || t >= code_hi) problems.push_back("patched branch at " + hexOf(at) + " leaves main's code (" + hexOf(t) + ")");
            }
        }
    }
    // 3. Each hook: same build (the moved instruction is still there), entry = b to its cave, cave leads back.
    std::set<u64> sites;
    for (const Target& t : r.hooks) {
        const std::string who = t.method + " at " + hexOf(t.address);
        if (!sites.insert(t.address).second) problems.push_back(who + ": hooked twice");
        if (t.address < text_off || t.address + 4 > text_off + text_size) {
            problems.push_back(who + ": not in .text");
            continue;
        }
        if (rd(mem, t.address) != t.first_instruction) {
            problems.push_back(who + ": main has " + hexOf(rd(mem, t.address)) + " there, the hook moved " + hexOf(t.first_instruction) +
                               " (another build?)");
        }
        const u32 entry = rd(patched, t.address);
        if (!isB(entry)) {
            problems.push_back(who + ": its entry is not patched into a branch");
            continue;
        }
        const u64 cave = branchTarget(entry, t.address);
        if (t.cave && cave != t.cave) problems.push_back(who + ": branches to " + hexOf(cave) + ", its cave is " + hexOf(t.cave));
        bool covered = false;
        for (const auto& s : spans) covered = covered || (cave >= s.first && cave < s.second);
        if (!covered) {
            problems.push_back(who + ": its cave at " + hexOf(cave) + " is not written by the patch");
            continue;
        }
        // The way back: a b to the next instruction; or, for a moved ret / b / br, that control flow in the cave.
        const u32 f = t.first_instruction;
        bool back = false;
        for (u64 a = cave; a + 4 <= code_hi && a < cave + 4 * 512 && !back; a += 4) {
            const u32 w = rd(patched, a);
            if (isB(w) && branchTarget(w, a) == t.address + 4) back = true;
            else if (isRet(f) && isRet(w)) back = true;
            else if (isB(f) && isB(w) && branchTarget(w, a) == branchTarget(f, t.address)) back = true;
            else if (isBr(f) && w == f) back = true;
        }
        if (!back) problems.push_back(who + ": no way back from its cave to " + hexOf(t.address + 4));
        // Inside a function: the cave keeps the live registers (sub sp first, add sp right before the moved one).
        if (t.mid) {
            bool restored = false;
            for (u64 a = cave + 4; a + 8 <= code_hi && a < cave + 4 * 512 && !restored; a += 4) {
                restored = rd(patched, a) == 0x910183FFu && rd(patched, a + 4) == f;
            }
            if (pcRelative(f) || rd(patched, cave) != 0xD10183FFu || !restored) {
                problems.push_back(who + ": hooked inside a function, but its cave doesn't keep x8-x17 and the flags around it");
            }
        }
    }
    // 4. Memory: counter and bits in the free bytes after .bss, up to the page end.
    u64 nbits = 0;
    if (r.record) {
        nbits = r.hooks.size() * 8;
    } else {
        for (size_t i = 0; i < r.achievements.size(); ++i) {
            const u64 v = r.by_name ? i : static_cast<u64>(std::max<s64>(0, r.achievements[i].value));
            nbits = std::max(nbits, v + 1);
        }
    }
    if (r.counter && (r.counter < end || r.counter + 4 > mapped)) {
        problems.push_back("counter at " + hexOf(r.counter) + " is outside the free bytes after .bss (" + hexOf(end) + "-" + hexOf(mapped) + ")");
    }
    if (r.bits < end || r.bits + (nbits + 7) / 8 > mapped) {
        problems.push_back("bits at " + hexOf(r.bits) + " (" + std::to_string((nbits + 7) / 8) + " bytes) are outside the free bytes after .bss (" +
                           hexOf(end) + "-" + hexOf(mapped) + ")");
    }
    if (r.report_status && (r.report_status < end || r.report_status + 16 > mapped)) {
        problems.push_back("direct report status at " + hexOf(r.report_status) + " is outside the free bytes after .bss");
    }
    if (r.resync_state && (r.resync_state < end || r.resync_state + 16 > mapped ||
                           (r.report_status && r.resync_state < r.report_status + 16 && r.report_status < r.resync_state + 16))) {
        problems.push_back("resync state at " + hexOf(r.resync_state) + " is outside the free bytes after .bss or overlaps the report's status");
    }
    if (problems.empty()) signHooks(mem, text_off, text_off + text_size, r);
    return problems.empty();
}

static void verifyLevel5(const Image& img, const Result& r, std::vector<std::string>& problems);

bool verify(const std::string& main_nso, Result& r) {
    if (!r.ok || r.hooks.empty()) return true;
    Image img;
    std::string why;
    std::vector<std::string> problems;
    if (!loadImage(main_nso, img, why, r.engine == "level5")) {
        problems.push_back("main: " + why);
    } else if (img.aarch32) {
        if (r.engine == "level5") verifyLevel5(img, r, problems);
        else problems.push_back("a 64-bit patch for a 32-bit main");
    } else {
        verifyImage(img.mem, img.text_off, img.text_size, img.ro_off, img.end, img.mapped, r, problems);
    }
    std::string detail;
    for (size_t i = 0; i < problems.size() && i < 3; ++i) detail += (i ? "; " : "") + problems[i];
    if (problems.size() > 3) detail += "; " + std::to_string(problems.size() - 3) + " more";
    if (problems.empty()) {
        if (!r.resync.empty()) {
            addCheck(r, "resync", true,
                     "calls " + r.resync + " on its 16th, 256th, 4096th... run. If the game crashes or freezes soon after "
                     "loading, suspect the resync first: uninstall the hook and report it (the check shows calls started "
                     "vs. returned)");
        }
        addCheck(r, "patch structure", true,
                 std::to_string(r.hooks.size()) + " hook(s): entries, caves, way back, bounds and memory checked against build " +
                     r.build_id.substr(0, 16));
        return true;
    }
    addCheck(r, "patch structure", false, detail);
    for (const auto& x : problems) r.log.push_back("patch check: " + x);
    r.ok = false;
    r.why = "the patch failed its structural check (" + problems[0] + "): not offered for install";
    return false;
}

bool codeFacts(const std::string& main_nso, const std::vector<u64>& addresses, std::vector<CodeFacts>& out, std::string& why) {
    out.clear();
    Image img;
    if (!loadImage(main_nso, img, why)) return false;
    const u64 lo = img.text_off, hi = img.text_off + img.text_size;
    std::map<u64, size_t> want;
    for (size_t i = 0; i < addresses.size(); ++i) {
        CodeFacts f;
        f.address = addresses[i];
        f.in_text = f.address >= lo && f.address + 4 <= hi;
        out.push_back(f);
        if (f.in_text) want.emplace(f.address, i);
    }
    if (want.empty()) return true;
    // Incoming: one pass over .text (b / bl) and the relocated pointers.
    for (u64 a = lo; a + 4 <= hi; a += 4) {
        const u32 w = img.rd32(a);
        if (!isB(w) && !isBl(w)) continue;
        const auto it = want.find(branchTarget(w, a));
        if (it == want.end()) continue;
        CodeFacts& f = out[it->second];
        if (isB(w)) {
            ++f.tail_calls;
            continue;
        }
        ++f.direct_calls;
        const u32 n = img.rd32(a + 4);
        const bool cb = ((n & 0x7E000000u) == 0x34000000u || (n & 0x7E000000u) == 0x36000000u) && (n & 31) == 0;   // cbz/cbnz/tbz/tbnz x0
        const bool cmp = (n & 0x1Fu) == 31 && ((n >> 5) & 31) == 0 &&
                         ((n & 0x7F000000u) == 0x71000000u || (n & 0x7F000000u) == 0x72000000u || (n & 0x7F200000u) == 0x6A000000u);   // cmp/tst w0
        f.tested_after += cb || cmp;
    }
    for (const auto& rel : img.relative) {
        const auto it = want.find(rel.second);
        if (it != want.end() && rel.first >= img.data_off) ++out[it->second].pointers;
    }
    // The body: up to the first ret.
    for (auto& f : out) {
        if (!f.in_text) continue;
        f.first = img.rd32(f.address);
        f.tail = isB(f.first);
        const u32 second = img.rd32(f.address + 4);
        f.stub = isRet(f.first) || ((f.first & 0x7F800000u) == 0x52800000u && (f.first & 31) == 0 && isRet(second));   // movz w0/x0, #imm; ret
        for (u64 a = f.address; a + 4 <= hi && f.length < 4096; a += 4) {
            const u32 w = img.rd32(a);
            ++f.length;
            if (isBl(w)) ++f.calls_out;
            if (isRet(w)) break;
        }
    }
    return true;
}

// ---- Level-5 (AArch32): RequestCheckTrophy puts the PlayStation version's trophy conditions back ----------------
namespace {

// Where a name's C string sits in .rodata (preceded by a 0), every copy.
std::vector<u64> cstrings(const Image& img, const std::string& name) {
    std::vector<u64> out;
    const u64 lo = img.ro_off, hi = std::min<u64>(img.ro_off + img.ro_size, img.mem.size());
    const std::string z = name + std::string(1, '\0');
    for (u64 a = lo; a + z.size() <= hi; ++a) {
        if (img.mem[a] == static_cast<u8>(z[0]) && (a == 0 || img.mem[a - 1] == 0) && std::memcmp(&img.mem[a], z.data(), z.size()) == 0) {
            out.push_back(a);
        }
    }
    return out;
}

bool inText32(const Image& img, u32 v) { return v >= img.text_off && v < img.text_off + img.text_size && (v & 3) == 0; }

// A function in the engine's tables: {name, 0, handler} (expression functions) or {name hash, name, handler}
// (script commands). 0 if missing or ambiguous.
u32 level5Function(const Image& img, const std::string& name, bool command, std::string& why) {
    const std::vector<u64> names = cstrings(img, name);
    std::set<u32> found;
    const u64 lo = img.ro_off, hi = img.mem.size();
    for (u64 a = lo + 4; a + 12 <= hi; a += 4) {
        const u32 w = img.rd32(a);
        if (std::find(names.begin(), names.end(), static_cast<u64>(w)) == names.end()) continue;
        if (command) {
            if (img.rd32(a - 4) == level5::nameHash(name) && inText32(img, img.rd32(a + 4))) found.insert(img.rd32(a + 4));
        } else if (img.rd32(a + 4) == 0 && inText32(img, img.rd32(a + 8))) {
            found.insert(img.rd32(a + 8));
        }
    }
    if (found.size() == 1) return *found.begin();
    why = found.empty() ? name + " isn't in main's " + (command ? "script command" : "expression function") + " table"
                        : name + " has " + std::to_string(found.size()) + " handlers";
    return 0;
}

} // namespace

Result makeLevel5(const std::string& main_nso, const std::string& tid) {
    Result r;
    r.engine = "level5";
    const std::string text = level5::builtinRules(tid);
    if (text.empty()) {
        r.why = "no Level-5 trophy rules for this title";
        return r;
    }
    std::vector<level5::Rule> rules;
    if (!level5::parseRules(text, rules, r.why)) {
        r.why = "Level-5 rules: " + r.why;
        return r;
    }
    Image img;
    if (!loadImage(main_nso, img, r.why, true)) return r;
    if (!img.aarch32) {
        r.why = "the Level-5 trophy hook is for 32-bit mains";
        return r;
    }
    if (!buildId(img, r)) return r;
    std::string why;
    const u32 entry = level5Function(img, "RequestCheckTrophy", true, why);
    if (!entry) {
        r.why = why;
        return r;
    }
    addCheck(r, "trophy command", true, "RequestCheckTrophy's handler at main+" + hexOf(entry));
    level5::Table table;
    std::map<std::string, u32> handlers;
    std::string missing;
    const bool built = level5::buildTable(rules, [&](const std::string& f) -> u32 {
        auto it = handlers.find(f);
        if (it != handlers.end()) return it->second;
        std::string w;
        const u32 h = level5Function(img, f, false, w);
        if (!h && missing.empty()) missing = w;
        handlers[f] = h;
        return h;
    }, table, why);
    if (!built) {
        r.why = missing.empty() ? why : missing;
        addCheck(r, "condition functions", false, r.why);
        return r;
    }
    addCheck(r, "condition functions", true, std::to_string(table.handlers.size()) + " found in the expression table");
    // Where it runs: RequestCheckTrophy (the PlayStation scripts' trophy check; the Switch scripts may never call
    // it), and the condition functions themselves, which the game's own event and quest conditions call. Entries
    // whose first instruction can't be moved are left out.
    // Condition functions first: RequestCheckTrophy (never called by Ni no Kuni's Switch scripts) goes when room is short.
    std::vector<std::pair<std::string, u32>> places;
    for (size_t k = 0; k < table.handlers.size(); ++k) places.emplace_back(table.names[k], table.handlers[k]);
    places.emplace_back("RequestCheckTrophy", entry);
    std::vector<level5::Entry> entries;
    std::vector<std::string> entry_names;
    for (const auto& pl : places) {
        const u32 first = img.rd32(pl.second);
        if (level5::armPcRelative(first) || (first >> 28) != 0xE) {
            r.log.push_back(pl.first + ": first instruction " + hexOf(first) + " can't be moved, not hooked");
            continue;
        }
        u32 fn = 0xFF;
        for (size_t k = 0; k < table.handlers.size(); ++k) {
            if (table.handlers[k] == pl.second) fn = static_cast<u32>(k);
        }
        entries.push_back(level5::Entry{pl.second, first, fn});
        entry_names.push_back(pl.first);
    }
    if (entries.empty()) {
        r.why = "no entry point whose first instruction can be moved";
        addCheck(r, "first instruction", false, r.why);
        return r;
    }
    const u64 nbits = static_cast<u64>(table.max_bit) + 1;
    const RamPlan ram = planRam(img.end, img.mapped, false, nbits + 128);   // + busy, last tick, seen
    r.counter = ram.counter;
    r.bits = ram.bits;
    const u64 state = (r.bits + (nbits + 7) / 8 + 3) & ~3ull;
    if (!ramCheck(r, img.mapped, nbits + 128, false)) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    const std::vector<Region> regions = codeRegions(img, std::vector<GmFunc>(), 0x800, r.log);
    const u64 room = regions.empty() ? 0 : regions[0].hi - regions[0].lo;
    level5::Cave cave;
    while (!entries.empty()) {
        cave = level5::caveCode(regions.empty() ? 0 : regions[0].lo, r.counter, r.bits, state, table, entries);
        if (!cave.bytes.empty() && cave.bytes.size() <= room) break;
        r.log.push_back(entry_names.back() + ": no room left after .text, not hooked");
        entries.pop_back();
        entry_names.pop_back();
    }
    if (entries.empty()) {
        r.why = "no free space after .text for the hook code (" + std::to_string(room) + " bytes there)";
        addCheck(r, "code room", false, r.why);
        return r;
    }
    const u64 at = regions[0].lo;
    addCheck(r, "code room", true, std::to_string(cave.bytes.size()) + " of " + std::to_string(room) + " bytes after .text");
    const char magic[] = "IPS32";
    r.ips.assign(magic, magic + 5);
    for (size_t o = 0; o < cave.bytes.size(); o += 0x8000) {
        ipsRecord(r.ips, at + o, std::vector<u8>(cave.bytes.begin() + static_cast<long>(o),
                                                 cave.bytes.begin() + static_cast<long>(std::min(cave.bytes.size(), o + 0x8000))));
    }
    for (size_t k = 0; k < entries.size(); ++k) {
        std::vector<u8> branch;
        put32(branch, level5::armB(entries[k].address, cave.stubs[k]));
        ipsRecord(r.ips, entries[k].address, branch);
        Target t;
        t.method = entry_names[k] == "RequestCheckTrophy"
                       ? "RequestCheckTrophy (Level-5 script command): checks the PlayStation version's trophy conditions"
                       : entry_names[k] + " (Level-5 condition function): checks them, at most every 2 s, with the functions the game already called";
        t.address = entries[k].address;
        t.first_instruction = entries[k].first;
        t.cave = cave.stubs[k];
        r.hooks.push_back(t);
    }
    const char eof[] = "EEOF";
    r.ips.insert(r.ips.end(), eof, eof + 4);
    r.enum_name = "numbers (Sony trophy id, Level-5 trophy_config)";
    for (const auto& rule : rules) {
        char b[24];
        std::snprintf(b, sizeof(b), "TROPHY_%d", rule.trophy);
        r.achievements.push_back(Achievement{b, rule.trophy, "", "", false});
    }
    r.log.push_back("32-bit main: " + std::to_string(rules.size()) + " trophy conditions (" + std::to_string(table.count) +
                    " terms, " + std::to_string(table.handlers.size()) + " game functions) checked from " +
                    std::to_string(entries.size()) + " entry point(s), at most every 2 s; counter at main+" + hexOf(r.counter) +
                    ", bits at main+" + hexOf(r.bits) + ", gate at main+" + hexOf(state));
    r.ok = true;
    return r;
}

// The 32-bit patch's structure: every record in the code pages, the entry's b to the cave, the cave's b back.
static void verifyLevel5(const Image& img, const Result& r, std::vector<std::string>& problems) {
    const u64 code_end = std::min<u64>((img.text_off + img.text_size + 0xFFF) & ~0xFFFull, img.ro_off);
    std::vector<u8> code(img.mem.begin(), img.mem.begin() + static_cast<long>(std::min<u64>(code_end, img.mem.size())));
    code.resize(static_cast<size_t>(code_end), 0);
    size_t p = 5;
    if (r.ips.size() < 9 || std::memcmp(r.ips.data(), "IPS32", 5) != 0) {
        problems.push_back("not an IPS32 patch");
        return;
    }
    while (true) {
        if (p + 4 > r.ips.size()) {
            problems.push_back("IPS without its end");
            return;
        }
        if (std::memcmp(&r.ips[p], "EEOF", 4) == 0) break;
        if (p + 6 > r.ips.size()) {
            problems.push_back("IPS record past the end");
            return;
        }
        const u64 off = (static_cast<u64>(r.ips[p]) << 24 | static_cast<u64>(r.ips[p + 1]) << 16 |
                         static_cast<u64>(r.ips[p + 2]) << 8 | r.ips[p + 3]) - 0x100;
        const size_t n = static_cast<size_t>(r.ips[p + 4]) << 8 | r.ips[p + 5];
        if (p + 6 + n > r.ips.size()) {
            problems.push_back("IPS record past the end");
            return;
        }
        if (off + n > code_end) {
            problems.push_back("record at " + hexOf(off) + " outside the code pages");
            return;
        }
        std::memcpy(&code[static_cast<size_t>(off)], &r.ips[p + 6], n);
        p += 6 + n;
    }
    auto word = [&](u64 a) {
        u32 w = 0;
        if (a + 4 <= code.size()) std::memcpy(&w, &code[static_cast<size_t>(a)], 4);
        return w;
    };
    for (const auto& h : r.hooks) {
        const u32 w = word(h.address);
        if (!level5::armIsB(w) || level5::armBTarget(w, h.address) != h.cave) {
            problems.push_back("the entry at " + hexOf(h.address) + " doesn't branch to its stub");
            continue;
        }
        if (img.rd32(h.address) != h.first_instruction) problems.push_back("the entry's instruction isn't the one the stub replays");
        // The stub: push {r12, lr}; mov r12, #fn; bl check; pop {r12, lr}; <first>; b entry + 4.
        const u32 bl = word(h.cave + 8);
        if (word(h.cave) != 0xE92D5000u || (word(h.cave + 4) & 0xFFFFFF00u) != 0xE3A0C000u ||
            (bl & 0xFF000000u) != 0xEB000000u || word(h.cave + 12) != 0xE8BD5000u ||
            word(h.cave + 16) != h.first_instruction || !level5::armIsB(word(h.cave + 20)) ||
            level5::armBTarget(word(h.cave + 20), h.cave + 20) != h.address + 4) {
            problems.push_back("the stub at " + hexOf(h.cave) + " doesn't replay the first instruction and branch back");
            continue;
        }
        const u64 check = level5::armBTarget(bl, h.cave + 8);
        if (check >= code_end || word(check) != 0xE92D5FFFu) problems.push_back("the stub's check routine isn't saved registers first");
    }
    u64 top = 0;
    for (const auto& a : r.achievements) top = std::max<u64>(top, static_cast<u64>(a.value));
    if (!r.bits || ((r.bits + (top + 1 + 7) / 8 + 3) & ~3ull) + 12 > img.mapped || r.counter < img.end) {
        problems.push_back("bit array or gate outside the free memory after .bss");
    }
}

} // namespace hook
