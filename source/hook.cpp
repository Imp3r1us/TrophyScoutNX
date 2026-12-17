#include "hook.h"

#include "analyzer.h"
#include "nso.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace hook {

namespace {

constexpr u32 kCaveInstructions = 17;
constexpr u64 kCaveStride = 80;          // 17 instructions, 16-aligned
constexpr size_t kMaxHooks = 4;
constexpr u32 kMaxValue = 4094;          // the range check is a 12-bit compare

struct Image {
    std::vector<u8> mem;
    u64 text_off = 0, text_size = 0, ro_off = 0, ro_size = 0, data_off = 0, data_size = 0, end = 0, mapped = 0;
    u8 build_id[32] = {};
    std::vector<std::pair<u64, u64>> relative;   // slot -> target (R_AARCH64_RELATIVE)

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

bool loadImage(const std::string& path, Image& img, std::string& why) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        why = "can't open " + path;
        return false;
    }
    std::vector<u8> file;
    {
        std::unique_ptr<u8[]> buf(new (std::nothrow) u8[1 << 20]);
        if (!buf) {
            std::fclose(fp);
            why = "out of memory";
            return false;
        }
        for (size_t n; (n = std::fread(buf.get(), 1, 1 << 20, fp)) > 0;) file.insert(file.end(), buf.get(), buf.get() + n);
    }
    std::fclose(fp);
    if (file.size() < sizeof(NsoHeader)) {
        why = "main is too small";
        return false;
    }
    NsoHeader h;
    std::memcpy(&h, file.data(), sizeof(h));
    if (std::memcmp(h.magic, "NSO0", 4) != 0) {
        why = "main is not an NSO";
        return false;
    }
    std::memcpy(img.build_id, h.module_id, 32);
    const NsoSegmentHeader* segs[3] = {&h.text, &h.rodata, &h.data};
    const u32 file_sizes[3] = {h.text_file_size, h.rodata_file_size, h.data_file_size};
    img.end = static_cast<u64>(h.data.memory_offset) + h.data.decompressed_size + h.bss_size;
    img.mapped = (img.end + 0xFFF) & ~0xFFFull;
    img.mem.assign(static_cast<size_t>(img.mapped), 0);
    for (int i = 0; i < 3; ++i) {
        const NsoSegmentHeader& s = *segs[i];
        if (static_cast<u64>(s.file_offset) + file_sizes[i] > file.size() ||
            static_cast<u64>(s.memory_offset) + s.decompressed_size > img.mem.size()) {
            why = "NSO segment out of range";
            return false;
        }
        u8* dst = &img.mem[s.memory_offset];
        if (h.flags & (1u << i)) {
            if (!nso::decompressLz4Block(&file[s.file_offset], file_sizes[i], dst, s.decompressed_size, why)) return false;
        } else {
            std::memcpy(dst, &file[s.file_offset], s.decompressed_size);
        }
    }
    img.text_off = h.text.memory_offset;
    img.text_size = h.text.decompressed_size;
    img.ro_off = h.rodata.memory_offset;
    img.ro_size = h.rodata.decompressed_size;
    img.data_off = h.data.memory_offset;
    img.data_size = h.data.decompressed_size;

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
    u64 rela = 0, relasz = 0, relaent = 24, relr = 0, relrsz = 0;
    for (u64 o = dyn; o + 16 <= img.mem.size(); o += 16) {
        const u64 tag = img.rd64(o), val = img.rd64(o + 8);
        if (tag == 0) break;
        if (tag == 7) rela = val;
        else if (tag == 8) relasz = val;
        else if (tag == 9) relaent = val;
        else if (tag == 0x24) relr = val;      // DT_RELR (newer SDKs): relative relocations, addend in place
        else if (tag == 0x23) relrsz = val;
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
    for (u64 o = rela; rela && o < rela + relasz; o += 24) {
        const u64 slot = img.rd64(o), info = img.rd64(o + 8), addend = img.rd64(o + 16);
        if ((info & 0xFFFFFFFFu) != 0x403 || slot + 8 > img.mem.size()) continue;
        std::memcpy(&img.mem[slot], &addend, 8);
        img.relative.emplace_back(slot, addend);
    }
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

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

bool contains(const std::string& s, const char* n) { return s.find(n) != std::string::npos; }

// A method that unlocks: Unlock / Award / Trigger / Grant... and not a getter, setter or UI.
bool unlockingName(const std::string& method, const std::string& type, std::string& reason) {
    const std::string l = lower(method), t = lower(type);
    if (method.find('<') != std::string::npos) {
        reason = "compiler-generated";
        return false;
    }
    const char* verbs[] = {"unlock", "award", "trigger", "grant", "give", "complete", "earn", "achieve", "report"};
    bool verb = false;
    for (const char* v : verbs) verb |= contains(l, v);
    if (!verb) {
        reason = "name doesn't unlock";
        return false;
    }
    const char* not_prefix[] = {"get", "is", "has", "can", "set", "show", "display", "reset", "clear", "load", "save",
                                "remove", "lock", "revoke", "check", "try", "find"};
    for (const char* p : not_prefix) {
        if (l.rfind(p, 0) == 0 && !(std::strcmp(p, "lock") == 0 && l.rfind("lockach", 0) == 0)) {
            reason = std::string("starts with ") + p;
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
    const char* other_platforms[] = {"steam", "xbox", "gdk", "ps4", "ps5", "playstation", "gog", "epic", "uwp",
                                     "winplatform", "windows"};
    for (const char* p : other_platforms) {
        if (contains(t, p)) {
            reason = "other platform's code";
            return false;
        }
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

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') o.push_back('\\'), o.push_back(static_cast<char>(c));
        else if (c < 0x20) o += ' ';
        else o.push_back(static_cast<char>(c));
    }
    return o;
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

} // namespace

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
std::vector<u32> caveCode(u64 cave, u64 counter, u64 bits, u32 a, u32 limit, u32 displaced, u64 back) {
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
    c.push_back(0x54000000u | (9u << 5) | 2);                                            // b.hs +9 (done)
    c.push_back(0x53000000u | (3 << 16) | (31 << 10) | (a << 5) | 10);                   // lsr  w10, wA, #3
    c.push_back(0x8B000000u | (10 << 16) | (9 << 5) | 9);                                // add  x9, x9, x10
    c.push_back(0x39400000u | (bits_off << 10) | (9 << 5) | 11);                         // ldrb w11, [x9, #4]
    c.push_back(0x12000800u | (a << 5) | 12);                                            // and  w12, wA, #7
    c.push_back(0x52800000u | (1 << 5) | 13);                                            // mov  w13, #1
    c.push_back(0x1AC02000u | (12 << 16) | (13 << 5) | 13);                              // lsl  w13, w13, w12
    c.push_back(0x2A000000u | (13 << 16) | (11 << 5) | 11);                              // orr  w11, w11, w13
    c.push_back(0x39000000u | (bits_off << 10) | (9 << 5) | 11);                         // strb w11, [x9, #4]
    c.push_back(displaced);                                                              // done: the moved instruction
    const s64 rel = static_cast<s64>(back - (cave + c.size() * 4)) / 4;
    c.push_back(0x14000000u | (static_cast<u32>(rel) & 0x3FFFFFFu));                    // b    back
    return c;
}

Result make(const std::string& main_nso, const std::vector<u8>& metadata) {
    Result r;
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

    il2cpp::Metadata md;
    if (!md.load(metadata, r.why)) return r;
    if (!md.tokensUsable()) {
        r.why = "metadata v" + std::to_string(md.version()) +
                " (Unity 2018 or older) keeps method addresses in another table: not supported yet";
        return r;
    }

    // Free space: code after .text (up to .rodata), the counter + bit array after .bss (up to the page end).
    const u64 cave_start = (img.text_off + img.text_size + 15) & ~15ull;
    const u64 cave_end = img.ro_off;
    const u64 ram_start = (img.end + 15) & ~15ull;
    const u64 ram_end = img.mapped;

    struct Candidate {
        Target t;
        int rank = 0;
    };
    std::vector<Candidate> best;
    std::vector<il2cpp::EnumMember> best_members;
    std::string best_enum;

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
        std::vector<std::pair<std::string, Module>> modules;
        for (size_t i = 0; i < md.methodCount(); ++i) {
            const il2cpp::MethodDef m = md.method(i);
            if (m.param_count < 1 || md.param(static_cast<size_t>(m.param_start)).type != byval) continue;
            const il2cpp::TypeDef owner = md.type(static_cast<size_t>(m.declaring_type));
            Candidate c;
            c.t.method = owner.full() + "." + m.name + "(" + md.param(static_cast<size_t>(m.param_start)).name + ")";
            std::string reason;
            if (!unlockingName(m.name, owner.full(), reason)) {
                r.log.push_back("  left out " + c.t.method + ": " + reason);
                continue;
            }
            if (m.flags & 0x400) {
                r.log.push_back("  left out " + c.t.method + ": abstract");
                continue;
            }
            // Its code: the image's method pointer table, row = token.
            const std::string image = md.imageOfType(m.declaring_type);
            Module mod;
            auto it = std::find_if(modules.begin(), modules.end(), [&](const auto& p) { return p.first == image; });
            if (it != modules.end()) {
                mod = it->second;
            } else {
                findModule(img, image, mod);
                modules.emplace_back(image, mod);
            }
            const u32 row = m.token & 0xFFFFFF;
            if (mod.count == 0 || row == 0 || row > mod.count) {
                r.log.push_back("  left out " + c.t.method + ": no method table for " + image);
                continue;
            }
            const u64 addr = img.rd64(mod.pointers + (row - 1) * 8ull);
            if (addr == 0 || addr < img.text_off || addr >= img.text_off + img.text_size) {
                r.log.push_back("  left out " + c.t.method + ": no code on Switch");
                continue;
            }
            size_t shared = 0;
            for (u32 k = 0; k < mod.count; ++k) shared += img.rd64(mod.pointers + k * 8ull) == addr;
            if (shared > 1) {
                r.log.push_back("  left out " + c.t.method + ": its code is shared with other methods");
                continue;
            }
            const u32 first = img.rd32(addr);
            if (pcRelative(first)) {
                r.log.push_back("  left out " + c.t.method + ": starts with a PC-relative instruction");
                continue;
            }
            c.t.address = addr;
            c.t.arg_register = (m.flags & 0x10) ? 0 : 1;   // instance methods get `this` in x0
            c.t.first_instruction = first;
            const std::string l = lower(m.name);
            c.rank = (contains(l, "unlock") || contains(l, "trigger") ? 2 : 1) + (contains(l, "achiev") || contains(l, "troph") ? 1 : 0);
            r.log.push_back("  candidate " + c.t.method + " at " + hexOf(addr));
            found.push_back(c);
        }
        if (found.size() > best.size() || (!found.empty() && found.size() == best.size() && members.size() > best_members.size())) {
            best = found;
            best_members = members;
            best_enum = full;
        }
    }
    if (best.empty()) {
        r.why = best_enum.empty() && r.log.size() <= 1
                    ? "no enum named after achievements in the metadata"
                    : "no method with code on Switch takes the achievement enum and unlocks (see the log)";
        return r;
    }
    std::stable_sort(best.begin(), best.end(), [](const Candidate& a, const Candidate& b) { return a.rank > b.rank; });
    if (best.size() > kMaxHooks) best.resize(kMaxHooks);

    s64 max_value = 0;
    for (const auto& m : best_members) max_value = std::max(max_value, m.value);
    const u32 limit = static_cast<u32>(max_value) + 1;
    r.counter = ram_start;
    r.bits = ram_start + 4;
    if (r.bits + (limit + 7) / 8 > ram_end) {
        r.why = "no free memory after .bss for the bit array";
        return r;
    }
    if (cave_start + best.size() * kCaveStride > cave_end) {
        r.why = "no free space after .text for the hook code";
        return r;
    }

    // IPS32: per hook, the branch at the method's entry and its cave.
    const char magic[] = "IPS32";
    r.ips.assign(magic, magic + 5);
    for (size_t i = 0; i < best.size(); ++i) {
        Target t = best[i].t;
        t.cave = cave_start + i * kCaveStride;
        const std::vector<u32> code =
            caveCode(t.cave, r.counter, r.bits, t.arg_register, limit, t.first_instruction, t.address + 4);
        std::vector<u8> bytes;
        for (u32 w : code) put32(bytes, w);
        ipsRecord(r.ips, t.cave, bytes);
        std::vector<u8> branch;
        put32(branch, 0x14000000u | (static_cast<u32>((static_cast<s64>(t.cave) - static_cast<s64>(t.address)) / 4) & 0x3FFFFFFu));
        ipsRecord(r.ips, t.address, branch);
        r.hooks.push_back(t);
    }
    const char eof[] = "EEOF";
    r.ips.insert(r.ips.end(), eof, eof + 4);

    r.enum_name = best_enum;
    for (const auto& m : best_members) r.achievements.push_back(Achievement{m.name, m.value, std::string(), std::string(), false});
    r.log.push_back("hooked " + std::to_string(r.hooks.size()) + " method(s); counter at main+" + hexOf(r.counter) +
                    ", bits at main+" + hexOf(r.bits));
    r.ok = true;
    return r;
}

std::string trophyList(const Result& r, const std::string& title_id, const std::string& game_name) {
    std::string o = "{\n";
    o += " \"title_id\": \"" + jsonEscape(title_id) + "\",\n";
    o += " \"name\": \"" + jsonEscape(game_name) + "\",\n";
    o += " \"_generated\": \"TrophyScout unlock hook: needs atmosphere/exefs_patches/TrophyScout_" + jsonEscape(title_id) +
         "/" + r.build_id_full + ".ips (same game version) and Atmosphere's cheat service on\",\n";
    o += " \"_enum\": \"" + jsonEscape(r.enum_name) + "\",\n";
    o += " \"_hooks\": [";
    for (size_t i = 0; i < r.hooks.size(); ++i) o += std::string(i ? ", " : "") + "\"" + jsonEscape(r.hooks[i].method) + "\"";
    char counter[64];
    std::snprintf(counter, sizeof(counter), "main+%llX", static_cast<unsigned long long>(r.counter));
    o += "],\n \"_calls_counter\": \"" + std::string(counter) + " (u32: how often the game called a hooked method)\",\n";
    o += " \"achievements\": [";
    std::vector<std::string> ids;
    for (size_t i = 0; i < r.achievements.size(); ++i) {
        const Achievement& a = r.achievements[i];
        const std::string pretty = a.display.empty() ? analyzer::prettyAchievementName(a.name) : a.display;
        std::string id = analyzer::slugify(a.name);
        for (int n = 2; std::find(ids.begin(), ids.end(), id) != ids.end(); ++n) id = analyzer::slugify(a.name) + "_" + std::to_string(n);
        ids.push_back(id);
        char addr[64], mask[16];
        std::snprintf(addr, sizeof(addr), "main+%llX", static_cast<unsigned long long>(r.bits + static_cast<u64>(a.value) / 8));
        std::snprintf(mask, sizeof(mask), "0x%X", 1u << (a.value % 8));
        o += std::string(i ? "," : "") + "\n  {\"id\": \"" + jsonEscape(id) + "\", \"name\": \"" + jsonEscape(pretty) +
             "\", \"desc\": \"" + jsonEscape(a.desc) + "\", \"points\": 10," + (a.hidden ? " \"hidden\": true," : "") +
             "\n   \"rule\": {\"type\": \"memory\", \"value_type\": \"u8\", \"cmp\": \"&\", "
             "\"target\": \"" + mask + "\", \"builds\": {\"" + r.build_id + "\": \"" + addr + "\"}},\n"
             "   \"_enum_value\": " + std::to_string(a.value) + "}";
    }
    o += "\n ]\n}\n";
    return o;
}

bool writeFiles(const Result& r, const std::string& dir, const std::string& title_id, const std::string& game_name,
                std::string& why, bool with_readme) {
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
    readme += "What it does: when the game unlocks an achievement it calls";
    for (const auto& h : r.hooks) readme += "\n  " + h.method;
    readme += "\nwith the achievement's " + r.enum_name + " value. The patch makes that call first set one bit\n";
    readme += "in main's free memory; TrophyNX's live module reads the bit and unlocks the achievement.\n";
    readme += "Only unlocks from now on are seen, not the ones earned before the patch.\n\n";
    readme += "Install: copy the atmosphere and switch folders of this folder to the root of the SD card,\n";
    readme += "make sure Atmosphere's cheats are on (TrophyNX reads memory through them), restart the game.\n";
    readme += "Uninstall: delete sdmc:/atmosphere/exefs_patches/TrophyScout_" + title_id + "\n";
    readme += "(and switch/TrophyNX/games/" + title_id + ".json, which replaces TrophyNX's own list for the game).\n\n";
    readme += "Check: the u32 at " + hexOf(r.counter) + " in main (EdiZon / Breeze) counts the hooked calls.\n\n";
    readme += "How it was found:\n";
    for (const auto& l : r.log) readme += "  " + l + "\n";
    if (!writeFile(patch_dir + "/" + r.build_id_full + ".ips", r.ips.data(), r.ips.size()) ||
        !writeFile(list_dir + "/" + title_id + ".json", list.data(), list.size()) ||
        (with_readme && !writeFile(dir + "/README.txt", readme.data(), readme.size()))) {
        why = "can't write the hook files in " + dir;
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

// A TrophyNX list this tool wrote (and may replace or delete).
bool ours(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    char buf[1024];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    buf[n] = 0;
    return std::strstr(buf, "TrophyScout unlock hook") != nullptr || std::strstr(buf, "GameUnlockNX unlock hook") != nullptr;
}

// Deletes a patch installed under the old name, so the game isn't patched twice.
void removeLegacy(const Result& r, const std::string& root, const std::string& title_id) {
    std::remove((legacyDir(root, title_id) + "/" + r.build_id_full + ".ips").c_str());
    rmdir(legacyDir(root, title_id).c_str());   // only if empty
}

} // namespace

bool installed(const Result& r, const std::string& root, const std::string& title_id) {
    return exists(patchPath(r, root, title_id)) || exists(legacyDir(root, title_id) + "/" + r.build_id_full + ".ips");
}

bool install(const Result& r, const std::string& root, const std::string& title_id, const std::string& game_name,
             std::string& why) {
    const std::string list = root + "/switch/TrophyNX/games/" + title_id + ".json";
    if (exists(list) && !ours(list)) {
        const std::string bak = list + ".bak";
        std::remove(bak.c_str());
        if (std::rename(list.c_str(), bak.c_str()) != 0) {
            why = "can't keep the existing list as " + bak;
            return false;
        }
    }
    if (!writeFiles(r, root, title_id, game_name, why, false)) return false;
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
    if (ours(list)) std::remove(list.c_str());
    const std::string bak = list + ".bak";
    if (!exists(list) && exists(bak)) std::rename(bak.c_str(), list.c_str());
    return true;
}

} // namespace hook
