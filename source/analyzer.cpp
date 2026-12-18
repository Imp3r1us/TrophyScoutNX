#include "analyzer.h"

#include <cxxabi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_set>

namespace analyzer {

namespace {

constexpr size_t kMinString = 4;
constexpr size_t kMaxString = 512;
constexpr size_t kReadChunk = 256 * 1024;
constexpr u32 kMaxTableBytes = 64u * 1024u * 1024u;   // dynsym / dynstr sanity cap

std::string lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return out;
}

bool startsWith(const std::string& s, const char* prefix) {
    return s.compare(0, std::strlen(prefix), prefix) == 0;
}

bool endsWith(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

bool contains(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

bool isAlnum(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

std::string extensionOf(const std::string& lower_s) {
    const size_t dot = lower_s.rfind('.');
    if (dot == std::string::npos || dot + 1 >= lower_s.size()) return "";
    return lower_s.substr(dot + 1);
}

// "troph" not in apostrophe / catastrophe / strophe.
bool hasTroph(const std::string& l) {
    for (size_t at = l.find("troph"); at != std::string::npos; at = l.find("troph", at + 1)) {
        if (at >= 1 && l[at - 1] == 's') continue;                       // strophe, apostrophe
        if (at >= 2 && l.compare(at - 2, 2, "as") == 0) continue;        // catastrophe
        return true;
    }
    return false;
}

} // namespace

// achievement, with the misspellings games ship with (Ittle Dew: UnlockAchivement, Achivement), or trophy.
bool achievementWord(const std::string& l) {
    return contains(l, "achiev") || contains(l, "achiv") || contains(l, "acheiv") || hasTroph(l);
}

namespace {

bool hasAchievementToken(const std::string& l) {
    return achievementWord(l) || startsWith(l, "ach_") || startsWith(l, "ach.");
}

std::string hex(u64 v, int width = 8) {
    char b[32];
    std::snprintf(b, sizeof(b), "0x%0*llX", width, static_cast<unsigned long long>(v));
    return b;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    out += b;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

// ' "_ref": "ACH_X (guess)",' for a draft entry matched to the reference list.
std::string refNote(const RefAchievement* r) {
    if (!r) return std::string();
    return " \"_ref\": \"" + jsonEscape(r->id.empty() ? r->name : r->id) + " (" + r->how + ")\",";
}

std::string demangle(const char* raw) {
    if (!raw || raw[0] != '_' || raw[1] != 'Z') return raw ? raw : "";
    int status = 0;
    char* d = abi::__cxa_demangle(raw, nullptr, nullptr, &status);
    if (status != 0 || !d) return raw;
    std::string out = d;
    std::free(d);
    return out;
}

struct EngineMarker {
    const char* marker;
    const char* engine;
};

// Case-sensitive substrings that give an engine or a save library away.
const EngineMarker kEngineMarkers[] = {
    {"il2cpp", "Unity (il2cpp)"},
    {"UnityEngine.", "Unity (il2cpp)"},
    {"Unity Technologies", "Unity (il2cpp)"},
    {"/Script/Engine", "Unreal Engine"},
    {"/Script/CoreUObject", "Unreal Engine"},
    {"++UE4+", "Unreal Engine"},
    {"++UE5+", "Unreal Engine"},
    {"YoYo Games", "GameMaker"},
    {"gml_Script", "GameMaker"},
    {"YYGML", "GameMaker"},
    {"Godot Engine", "Godot"},
    {"GDScript", "Godot"},
    {"Microsoft.Xna.Framework", "MonoGame / FNA (C#)"},
    {"MonoGame", "MonoGame / FNA (C#)"},
    {"cocos2d", "Cocos2d-x"},
    {"RPG Maker", "RPG Maker"},
    {"rpg_core", "RPG Maker"},
    {"Clickteam", "Clickteam Fusion"},
    {"Defold", "Defold"},
    {"love.graphics", "LOVE (Lua)"},
    {"renpy", "Ren'Py"},
    {"hxcpp", "Haxe (hxcpp)"},
    {"ES3Defaults", "Easy Save 3"},
    {"ES3Settings", "Easy Save 3"},
    {"Easy Save 3", "Easy Save 3"},
    {"lua_pcall", "Lua scripting"},
};

struct FeatureMarker {
    const char* raw_substring;    // in the mangled symbol name
    const char* also;             // second substring that must be there too, or nullptr
    const char* feature;
};

const FeatureMarker kFeatureMarkers[] = {
    {"MountSaveData", nullptr, "mounts its save with nn::fs::MountSaveData"},
    {"EnsureSaveData", nullptr, "creates its save with nn::fs::EnsureSaveData"},
    {"CommitSaveData", nullptr, "writes its save with nn::fs::CommitSaveData"},
    {"MountCacheStorage", nullptr, "keeps data in cache storage (nn::fs::MountCacheStorage)"},
    {"6crypto", "Aes", "AES from nn::crypto: the save may be encrypted"},
    {"6crypto", "Sha", "hashes from nn::crypto (save checksums?)"},
    {"7account", nullptr, "per-user data (nn::account)"},
    {"3aoc", nullptr, "DLC (nn::aoc)"},
    {"LZ4_decompress", nullptr, "LZ4 (compressed data, maybe the save)"},
    {"ZSTD_decompress", nullptr, "Zstandard (compressed data, maybe the save)"},
};

const char* kIdClassSuffixes[] = {
    "manager", "mgr", "data", "system", "info", "list", "count", "type", "table", "service", "handler",
    "callback", "event", "popup", "ui", "window", "menu", "screen", "controller", "component", "module",
    "name", "desc", "description", "icon", "progress", "status", "state", "base", "interface", "impl",
    "def", "definition", "entry", "record", "param", "params", "config", "settings", "achievements",
    "trophies", "achievement", "trophy", "id", "ids", "key", "keys", "notification", "view", "panel",
    "widget", "worker", "provider", "helper", "wrapper", "proxy", "bridge", "formatter",
};

// Platform tags whose digits aren't an id's number: PS4TrophyManager, XB1AchievementManager, PS3GotAchivement.
const char* kPlatformTags[] = {"xbox360", "x360", "ps3", "ps4", "ps5", "xb1", "psp", "3ds"};

const char* kVerbPrefixes[] = {
    "get", "set", "unlock", "is", "has", "on", "check", "reset", "clear", "show", "update", "init", "load",
    "save", "request", "report", "send", "fetch", "store", "add", "remove", "query", "register", "create",
    "open", "close", "sync", "award", "give", "grant", "can", "try", "post", "submit",
};

// Words of engine / platform achievement APIs (GameMaker's achievement_post_score, YoYo_AchievementsAvailable,
// psn_unlock_trophy...). An id made only of these words is an API name, not one of the game's achievements.
const char* kApiWords[] = {
    "achievement", "achievements", "trophy", "trophies", "ach", "post", "score", "increment", "login", "logout",
    "reset", "show", "leaderboard", "leaderboards", "load", "loaded", "friends", "friend", "get", "set", "pic",
    "send", "challenge", "challenges", "notifications", "notification", "map", "completed", "by", "remote",
    "received", "list", "launched", "filter", "all", "players", "only", "favorites", "alt", "type", "info", "event",
    "status", "progress", "our", "stat", "stats", "available", "cache", "unlock", "unlocked", "state", "setup",
    "init", "clear", "yoyo", "yo", "psn", "steam", "xbox", "xboxone", "xboxlive", "gml", "of", "add", "remove", "id",
    "ids", "name", "names", "count", "data", "manager", "system", "core", "api", "callback", "handler", "user",
    "users", "query", "request", "response", "result", "is", "has", "on", "and", "the", "to", "for", "new", "update",
    "write", "read", "delegate", "signature", "notify", "db", "table", "utility", "util", "proxy", "library",
    "blueprint", "debug", "object", "subsystem", "online", "platform", "service", "interface", "impl", "item",
    "items", "strings", "string", "screen", "popup", "panel", "ui", "icon", "texture", "atlas", "sprite", "sprites",
    "value", "values", "delay", "fill", "label", "description", "descriptions", "percent", "percentage",
    "percentages", "global", "ready", "call", "t", "c", "s", "u", "a", "f", "e", "async", "task", "unlocks",
};

// Epic Online Services SDK names (l lowercase): EOS_Achievements_CopyAchievementDefinitionV2ByIndex,
// CopyAchievementDefinitionV2ByIndexOptionsInternal, Addnotifyachievementsunlockedv2ApiLatest,
// HiddenAchievementIds_DEPRECATED, statName2AchievementProgressValues.
bool eosSdkName(const std::string& l) {
    if (startsWith(l, "eos_")) return true;
    const char* markers[] = {"apilatest", "optionsinternal", "_deprecated", "definitionv2", "copyachievementdefinition",
                             "copyplayerachievement", "copyunlockedachievement", "notifyachievementsunlocked",
                             "statname2achievement", "playerachievement_release", "unlockedachievement_release",
                             "definition_release"};
    for (const char* m : markers) {
        if (contains(l, m)) return true;
    }
    return false;
}

bool onlyApiWords(const std::string& s) {
    std::vector<std::string> words;
    std::string w;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (!isAlnum(c)) {
            if (!w.empty()) words.push_back(lower(w)), w.clear();
            continue;
        }
        if (!w.empty() && isUpper(c) && !isUpper(w.back())) words.push_back(lower(w)), w.clear();
        w.push_back(c);
    }
    if (!w.empty()) words.push_back(lower(w));
    if (words.empty()) return false;
    for (const auto& word : words) {
        bool api = false;
        for (const char* k : kApiWords) api |= word == k;
        if (!api) return false;
    }
    return true;
}

// "unlock" in lock / mutex messages, not achievements.
bool lockNoise(const std::string& l) {
    const char* noise[] = {"mutex", "lock(", "::unlock", "unlockread", "unlockwrite", "unique_lock", "recursive lock",
                           "->unlock", ".unlock", "lock a second", "unlockchannel", "unlockdsp", "not locked"};
    for (const char* n : noise) {
        if (contains(l, n)) return true;
    }
    return false;
}

const char* kStrongSaveExt[] = {"sav", "save", "sv", "sav2", "es3", "sgb", "slot"};
const char* kWeakSaveExt[] = {"dat", "bin", "json", "ini", "xml", "cfg", "data", "txt"};
const char* kSaveWords[] = {"save", "slot", "profile", "progress", "achiev", "troph", "record", "user",
                            "config", "option", "setting", "persist", "stat"};

// Printable ASCII runs of a segment (NUL or any other byte ends one). [skip_begin, skip_end) is left out:
// the dynamic string table, read on its own as symbols.
bool extractStrings(FILE* fp, const NsoSegmentInfo& seg, u64 skip_begin, u64 skip_end, StringCollector& col,
                    const std::function<void(u64 done)>& on_chunk) {
    if (seg.decompressed_size == 0) return true;
    if (std::fseek(fp, static_cast<long>(seg.output_offset), SEEK_SET) != 0) return false;

    std::unique_ptr<u8[]> buf(new (std::nothrow) u8[kReadChunk]);
    if (!buf) return false;

    std::string cur;
    u64 cur_start = 0;
    bool overlong = false;
    u64 off = seg.output_offset;
    const u64 end = seg.output_offset + seg.decompressed_size;

    auto flush = [&]() {
        if (!overlong && cur.size() >= kMinString) {
            col.onString(cur, seg.name, cur_start, static_cast<u64>(seg.memory_offset) + (cur_start - seg.output_offset));
        }
        cur.clear();
        overlong = false;
    };
    // UTF-16LE runs too (C# / MonoGame and Unreal TEXT() literals): (printable, 0) pairs, one run per alignment.
    std::string wide[2];
    u64 wide_start[2] = {0, 0};
    u8 prev = 0, prev2 = 0;
    auto flushW = [&](int k) {
        if (wide[k].size() >= kMinString && wide[k].size() < kMaxString) {
            col.onString(wide[k], seg.name, wide_start[k],
                         static_cast<u64>(seg.memory_offset) + (wide_start[k] - seg.output_offset));
        }
        wide[k].clear();
    };

    while (off < end) {
        const size_t want = static_cast<size_t>(std::min<u64>(kReadChunk, end - off));
        const size_t got = std::fread(buf.get(), 1, want, fp);
        if (got == 0) return false;
        for (size_t i = 0; i < got; ++i) {
            const u64 pos = off + i;
            const u8 c = buf[i];
            const bool skipped = pos >= skip_begin && pos < skip_end;
            if (!skipped && c >= 0x20 && c < 0x7F) {
                if (cur.empty() && !overlong) cur_start = pos;
                if (cur.size() < kMaxString) cur.push_back(static_cast<char>(c));
                else overlong = true;
            } else {
                flush();
            }
            if (pos > seg.output_offset) {
                const int k = static_cast<int>(pos & 1);
                // A run starts after a non-printable byte, else it's the end of an ASCII string ("...d\0A\0C\0").
                const bool starts_ok = !wide[k].empty() || prev2 < 0x20 || prev2 >= 0x7F || pos < seg.output_offset + 2;
                if (!skipped && c == 0 && prev >= 0x20 && prev < 0x7F && starts_ok) {
                    if (wide[k].empty()) wide_start[k] = pos - 1;
                    if (wide[k].size() <= kMaxString) wide[k].push_back(static_cast<char>(prev));
                } else {
                    flushW(k);
                }
            }
            prev2 = prev;
            prev = c;
        }
        off += got;
        if (on_chunk) on_chunk(off - seg.output_offset);
    }
    flush();
    flushW(0);
    flushW(1);
    return true;
}

const char* symbolCategory(const std::string& raw_lower, bool imported) {
    if (achievementWord(raw_lower) || contains(raw_lower, "unlock")) {
        return "achievement";
    }
    if (contains(raw_lower, "crypt") || contains(raw_lower, "aes") || contains(raw_lower, "cipher") ||
        contains(raw_lower, "rijndael") || contains(raw_lower, "xorshift") || contains(raw_lower, "xxtea") ||
        contains(raw_lower, "blowfish") || contains(raw_lower, "chacha")) {
        return "crypto";
    }
    if (contains(raw_lower, "save") || contains(raw_lower, "serializ")) return "save";
    if (imported && contains(raw_lower, "2nn2fs")) return "sdk";
    return nullptr;
}

#pragma pack(push, 1)
struct Elf64Sym {
    u32 st_name;
    u8 st_info;
    u8 st_other;
    u16 st_shndx;
    u64 st_value;
    u64 st_size;
};
#pragma pack(pop)
static_assert(sizeof(Elf64Sym) == 24, "Elf64_Sym is 24 bytes");

bool readAt(FILE* fp, u64 off, void* dst, size_t n) {
    return std::fseek(fp, static_cast<long>(off), SEEK_SET) == 0 && std::fread(dst, 1, n, fp) == n;
}

void readSymbols(FILE* fp, const NsoDecompressResult& layout, const NsoSegmentInfo& rodata, Analysis& a) {
    const NsoRelativeExtent str = layout.dynstr;
    const NsoRelativeExtent sym = layout.dynsym;
    if (str.size == 0 || sym.size < sizeof(Elf64Sym)) {
        a.notes.push_back("No dynamic symbol table: function names aren't available for this game.");
        return;
    }
    if (str.size > kMaxTableBytes || sym.size > kMaxTableBytes ||
        static_cast<u64>(str.offset) + str.size > rodata.decompressed_size ||
        static_cast<u64>(sym.offset) + sym.size > rodata.decompressed_size) {
        a.notes.push_back("The dynamic symbol table is outside .rodata or too big: skipped.");
        return;
    }

    std::vector<char> names(static_cast<size_t>(str.size) + 1, '\0');
    std::vector<u8> table(sym.size);
    if (!readAt(fp, rodata.output_offset + str.offset, names.data(), str.size) ||
        !readAt(fp, rodata.output_offset + sym.offset, table.data(), sym.size)) {
        a.notes.push_back("Couldn't read the dynamic symbol table.");
        return;
    }

    size_t per_category[4] = {0, 0, 0, 0};
    const char* cats[4] = {"achievement", "crypto", "save", "sdk"};
    std::vector<bool> feature_seen(sizeof(kFeatureMarkers) / sizeof(kFeatureMarkers[0]), false);

    const size_t count = sym.size / sizeof(Elf64Sym);
    for (size_t i = 0; i < count; ++i) {
        Elf64Sym s;
        std::memcpy(&s, table.data() + i * sizeof(Elf64Sym), sizeof(s));
        if (s.st_name == 0 || s.st_name >= str.size) continue;
        const char* raw = names.data() + s.st_name;
        if (!raw[0]) continue;

        ++a.symbols_total;
        const bool imported = s.st_shndx == 0;
        const bool function = (s.st_info & 0xF) == 2;   // STT_FUNC
        if (imported) ++a.symbols_imported;
        else if (function) ++a.functions_exported;

        const std::string raw_s = raw;
        if (imported) {
            for (size_t f = 0; f < feature_seen.size(); ++f) {
                const FeatureMarker& m = kFeatureMarkers[f];
                if (!feature_seen[f] && contains(raw_s, m.raw_substring) && (!m.also || contains(raw_s, m.also))) {
                    feature_seen[f] = true;
                    a.features.push_back(m.feature);
                }
            }
        }

        const char* cat = symbolCategory(lower(raw_s), imported);
        if (!cat) continue;
        size_t ci = 0;
        while (ci < 4 && std::strcmp(cats[ci], cat) != 0) ++ci;
        if (ci >= 4 || per_category[ci] >= kMaxSymbolsPerCategory) continue;
        ++per_category[ci];

        FoundSymbol fs;
        fs.raw = raw_s;
        fs.name = demangle(raw);
        fs.category = cat;
        fs.imported = imported;
        fs.function = function;
        fs.address = imported ? 0 : s.st_value;
        a.symbols.push_back(std::move(fs));
    }
}

void guessReaderImpl(Analysis& a) {
    auto has = [&](const char* engine) {
        return std::find(a.engines.begin(), a.engines.end(), engine) != a.engines.end();
    };
    if (has("Easy Save 3")) {
        a.reader_guess = "es3";
        a.reader_reason = "Easy Save 3 found: saves are ES3 (often encrypted; TrophyNX finds the password in the game's files).";
    } else if (has("Unity (il2cpp)") || has("Unity (Mono)")) {
        a.reader_guess = "json";
        a.reader_reason = "Unity: saves are usually JSON (JsonUtility / Newtonsoft), NRBF or Easy Save 3. Check the save in Save Lab.";
        if (a.game_files_notes.empty()) {
            a.notes.push_back("Unity il2cpp: the game's C# strings (achievement ids, save keys) are in the romfs, "
                              "Data/Managed/Metadata/global-metadata.dat, not in main.");
        }
    } else if (has("Unreal Engine")) {
        a.reader_guess = "gvas";
        a.reader_reason = "Unreal Engine: saves are usually GVAS (sometimes AES-encrypted: see the key candidates).";
        a.notes.push_back("Unreal: achievement names (FNames) are in the .pak / IoStore files; their AES key, "
                          "if they are encrypted, is usually a 32-byte value in .rodata.");
    } else if (has("GameMaker")) {
        a.reader_guess = "gamemaker";
        a.reader_reason = "GameMaker: saves are usually ini / text lines.";
        if (a.game_files_notes.empty()) {
            a.notes.push_back("GameMaker: the game's code and strings are in the romfs data.win, not in main.");
        }
    } else if (has("RPG Maker")) {
        a.reader_guess = "rpgmaker";
        a.reader_reason = "RPG Maker game.";
    } else if (has("MonoGame / FNA (C#)")) {
        a.reader_guess = "nrbf";
        a.reader_reason = "C# (XNA family): saves are often .NET BinaryFormatter (NRBF), XML or JSON.";
    } else {
        a.reader_guess = "binary_le";
        a.reader_reason = "Native game: map the values with Save Lab captures and diffs (binary_le offsets).";
    }

    const bool crypto = std::any_of(a.features.begin(), a.features.end(), [](const std::string& f) {
        return f.find("AES") != std::string::npos;
    });
    if (crypto || !a.key_candidates.empty()) {
        a.notes.push_back("If the save looks random, try the key candidates as AES keys (TrophyNX's decrypt "
                          "\"aes-ecb\" on the aes-key-scan branch). Never commit a real key.");
    }
    if (a.achievement_ids.empty()) {
        a.notes.push_back("No achievement ids in main: the draft has no achievements. Use Steam's list "
                          "(tools/pc2switch) or Save Lab instead.");
    }
}

} // namespace

StringCollector::StringCollector(Analysis& a) : a_(a) {
    for (const auto& f : a.achievement_ids) ids_.insert(f.text);
    for (const auto& f : a.achievement_strings) texts_.insert(f.text);
    for (const auto& f : a.save_hints) saves_.insert(f.text);
    for (const auto& f : a.key_candidates) keys_.insert(f.text);
}

void StringCollector::onString(const std::string& s, const std::string& where, u64 file_offset, u64 address) {
    ++a_.strings_seen;
    for (const auto& m : kEngineMarkers) {
        if (contains(s, m.marker)) addEngine(m.engine, s);
    }
    const std::string l = lower(s);
    if (hasAchievementToken(l) || (contains(l, "unlock") && !lockNoise(l))) {
        if (looksLikeAchievementId(s)) {
            add(a_.achievement_ids, ids_, kMaxAchievementIds, s, where, file_offset, address);
        } else {
            add(a_.achievement_strings, texts_, kMaxAchievementStrings, s, where, file_offset, address);
        }
    }
    if (looksLikeSaveHint(s)) add(a_.save_hints, saves_, kMaxSaveHints, s, where, file_offset, address);
    if (looksLikeKey(s)) add(a_.key_candidates, keys_, kMaxKeyCandidates, s, where, file_offset, address);
}

void StringCollector::addEngine(const std::string& engine, const std::string& evidence) {
    if (std::find(a_.engines.begin(), a_.engines.end(), engine) != a_.engines.end()) return;
    a_.engines.push_back(engine);
    a_.engine_evidence.push_back(evidence.size() > 80 ? evidence.substr(0, 77) + "..." : evidence);
}

void StringCollector::onIdCandidate(const std::string& s, const std::string& where, u64 file_offset) {
    if (texts_.count(s)) return;
    add(a_.achievement_ids, ids_, kMaxAchievementIds, s, where, file_offset, file_offset);
}

void StringCollector::onAchievementText(const std::string& s, const std::string& where, u64 file_offset) {
    if (ids_.count(s)) return;
    add(a_.achievement_strings, texts_, kMaxAchievementStrings, s, where, file_offset, file_offset);
}

void StringCollector::add(std::vector<FoundString>& out, std::unordered_set<std::string>& seen, size_t cap,
                          const std::string& s, const std::string& where, u64 file_offset, u64 address) {
    if (out.size() >= cap || !seen.insert(s).second) return;
    FoundString f;
    f.text = s;
    f.file_offset = file_offset;
    f.segment = where;
    f.address = address;
    out.push_back(std::move(f));
}

void guessReader(Analysis& a) {
    // Notes are rebuilt: drop the ones guessReaderImpl added last time.
    std::vector<std::string> kept;
    for (const auto& n : a.notes) {
        if (n.rfind("No dynamic symbol", 0) == 0 || n.rfind("The dynamic symbol", 0) == 0 ||
            n.rfind("Couldn't read the dynamic", 0) == 0) {
            kept.push_back(n);
        }
    }
    a.notes = kept;
    guessReaderImpl(a);
}

bool isAchievementEnumName(const std::string& type_name) {
    const std::string l = lower(type_name);
    // Short forms: AchType, AchId, EAchType, TrophyType (the word "Ach" followed by a capital).
    const size_t ach = type_name.find("Ach");
    const bool short_form = ach != std::string::npos && (ach == 0 || type_name[ach - 1] == 'E' || type_name[ach - 1] == '.') &&
                            ach + 3 < type_name.size() && type_name[ach + 3] >= 'A' && type_name[ach + 3] <= 'Z';
    if (!hasAchievementToken(l) && !short_form) return false;
    // settings and states around achievements, not a list of them: BossAchievementDelayValue, EAchievementStatus
    const char* not_lists[] = {"delay", "value", "status", "state", "result", "error", "platform", "mode", "sort",
                               "filter", "flags", "option", "setting", "popup", "notification"};
    for (const char* w : not_lists) {
        if (endsWith(l, w)) return false;
    }
    return true;
}

bool isSentinelMember(const std::string& member) {
    const std::string l = lower(member);
    const char* x[] = {"none", "max", "num", "count", "invalid", "unknown", "all", "begin", "end", "first", "last",
                       "default", "null", "length", "size", "total", "undefined", "empty", "nothing"};
    for (const char* w : x) {
        if (l == w) return true;
        const std::string under = std::string(w) + "_", tail = std::string("_") + w;
        if (startsWith(l, under.c_str()) || endsWith(l, tail.c_str())) return true;
    }
    return startsWith(l, "max") && l.size() <= 6;   // MAX_, Max1
}

bool looksLikeAchievementId(const std::string& s) {
    // Enum values (Unreal / C++ reflection): EAchievementType::EPILOGUE_CLEAR, EKSBitFlag::LF_..._Achievement.
    const size_t colons = s.find("::");
    if (colons != std::string::npos) {
        const std::string type = s.substr(0, colons), value = s.substr(colons + 2);
        if (type.empty() || value.size() < 3 || value.size() > 64 || value.find("::") != std::string::npos) return false;
        for (char c : type) {
            if (!isAlnum(c) && c != '_') return false;
        }
        bool constant = true, lower_c = false;
        for (char c : value) {
            constant &= isUpper(c) || isDigit(c) || c == '_';
            lower_c |= c >= 'a' && c <= 'z';
            if (!isAlnum(c) && c != '_') return false;
        }
        const std::string lv = lower(value);
        const char* sentinels[] = {"none", "max", "num", "count", "invalid", "locked", "unlocked", "unknown", "all",
                                   "begin", "end", "first", "last", "default", "null"};
        for (const char* x : sentinels) {
            if (lv == x || endsWith(lv, (std::string("_") + x).c_str()) || startsWith(lv, (std::string(x) + "_").c_str())) {
                return false;
            }
        }
        if (hasAchievementToken(lower(type)) && constant) return true;   // EAchievementType::EPILOGUE_CLEAR
        return lower_c ? looksLikeAchievementId(value) : hasAchievementToken(lv) && value.find('_') != std::string::npos;
    }
    if (s.size() < 4 || s.size() > 64) return false;
    // Java / C# class paths: com.megacrit.cardcrawl.screens.stats.AchievementItem
    if (std::count(s.begin(), s.end(), '.') >= 2) return false;
    for (char c : s) {
        if (!isAlnum(c) && c != '_' && c != '.' && c != '-') return false;
    }
    const std::string l = lower(s);
    if (!hasAchievementToken(l)) return false;

    const std::string ext = extensionOf(l);
    if (!ext.empty()) {
        const char* file_ext[] = {"sav", "save", "dat", "bin", "json", "txt", "png", "xml", "ini", "es3", "cfg",
                                  "lua", "csv", "bytes", "asset", "prefab", "jpg", "dds", "bntx", "msbt", "h", "cpp",
                                  "dll", "exe", "so", "nro", "nso", "cs", "core", "ftd", "bf", "bmd", "pak", "cpk",
                                  "uasset", "umap", "tbl", "bfres", "sarc", "arc"};
        for (const char* e : file_ext) {
            if (ext == e) return false;
        }
    }

    for (const char* v : kVerbPrefixes) {
        const size_t n = std::strlen(v);
        if (l.size() > n && l.compare(0, n, v) == 0 && (isUpper(s[n]) || s[n] == '_')) return false;
    }
    // Code around achievements, not ids: member fields (m_bAchieved), C types (UserAchievementStored_t), error
    // codes (ACHIEVEMENTS_ERR_NOT_AUTHORIZED), Blueprint functions (BPF_GetCurrent...), procedures
    // (FLD_LMAP_SPOT_TROPHY_PROC), string table ids (IDS_RR2P_GOAL_TROPHY).
    // Unreal Blueprint names too: BP_LibraryAchievements_C, BPE_UnlockAchievement_Debug, bpp__AchievementID__pf.
    if (startsWith(l, "bp_") || startsWith(l, "bpe_") || startsWith(l, "bpp_") || startsWith(l, "bpv_") ||
        startsWith(l, "test") || endsWith(l, "_c") || endsWith(l, "_debug") || endsWith(l, "__pf") ||
        contains(l, "__pf_")) {
        return false;
    }
    if (startsWith(l, "m_") || startsWith(l, "bpf_") || startsWith(l, "ids_") || endsWith(l, "_t") ||
        endsWith(l, "_proc") || contains(l, "_err_") || endsWith(l, "_err")) {
        return false;
    }
    // Unreal user-struct members: Name_27_60B71A0F4832E9040221909BE2F01440 (a 32-digit hex GUID).
    {
        size_t run = 0;
        for (char c : s) {
            const bool hex = isDigit(c) || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
            run = hex ? run + 1 : 0;
            if (run >= 32) return false;
        }
    }

    // Digits inside platform tags don't count as the id's number.
    std::string no_tags = l;
    for (const char* t : kPlatformTags) {
        for (size_t at; (at = no_tags.find(t)) != std::string::npos;) no_tags.replace(at, std::strlen(t), "_");
    }
    bool has_digit = false, has_upper = false, has_sep = false;
    for (char c : no_tags) has_digit |= isDigit(c);
    for (char c : s) {
        has_upper |= isUpper(c);
        has_sep |= c == '_' || c == '.' || c == '-';
    }
    // "comsachievementcache": one run-together lowercase word reads as an internal name, not an id.
    if (!has_digit && !has_upper && !has_sep) return false;
    if (!has_digit && onlyApiWords(s)) return false;
    if (contains(l, "steamapi") || contains(l, "isteamuserstats") || contains(l, "callresult")) return false;
    // Epic Online Services SDK (C functions EOS_Achievements_..., the C# wrapper's names in global-metadata):
    // Among Us listed 25 of them as achievements.
    if (eosSdkName(l)) return false;
    // CamelCase without '_' or digits is a code name (HandleAchievementUnlocked, AchieveTypes, _trophySprites):
    // ids have separators or numbers (ACH_BOSS_RUSH, Trophy_01, ach12).
    {
        size_t inner_sep = 0;
        for (size_t i = 1; i + 1 < s.size(); ++i) inner_sep += s[i] == '_' || s[i] == '.' || s[i] == '-';
        bool lower_seen = false;
        for (char c : s) lower_seen |= c >= 'a' && c <= 'z';
        if (!has_digit && inner_sep == 0 && lower_seen) return false;
    }
    if (!has_digit) {
        for (const char* suf : kIdClassSuffixes) {
            if (endsWith(l, suf)) return false;
        }
    }

    // Something has to be left once the achievement word is gone: "Achievement_BossRush", "ACH_12".
    size_t token_len = 0;
    const char* tokens[] = {"achievements", "achievement", "achiev", "achivements", "achivement", "achiv", "trophies",
                            "trophy", "troph", "ach_", "ach."};
    for (const char* t : tokens) {
        if (contains(l, t)) {
            token_len = std::strlen(t);
            break;
        }
    }
    size_t rest = 0;
    for (char c : s) rest += isAlnum(c) ? 1 : 0;
    rest = rest > token_len ? rest - token_len : 0;
    return has_digit || rest >= 3;
}

bool looksLikeSaveHint(const std::string& s) {
    if (s.size() < 3 || s.size() > 96) return false;
    for (char c : s) {
        if (c == ' ' || c == '"' || c == '<' || c == '>' || c == '|') return false;
    }
    const std::string l = lower(s);
    if (startsWith(l, "save:") || startsWith(l, "savedata:") || startsWith(l, "save_data:")) return true;
    if ((contains(l, "savedata") || contains(l, "save_data") || contains(l, "savegame")) && contains(l, "/")) return true;

    const std::string ext = extensionOf(l);
    if (ext.empty() || ext.size() > 5) return false;
    // Random bytes that happen to end in ".sv" (Among Us: "m4Y.SV", "pP.sAv", ",.sv"): a real extension is in one
    // case, and a name of fewer than 4 characters is a slot number ("0.sav") or a save word.
    {
        const std::string raw_ext = s.substr(s.size() - ext.size());
        bool up = false, low = false;
        for (char c : raw_ext) up |= isUpper(c), low |= c >= 'a' && c <= 'z';
        if (up && low) return false;
        const size_t slash = s.find_last_of("/\\:");
        const std::string stem = s.substr(slash == std::string::npos ? 0 : slash + 1,
                                          s.size() - ext.size() - 1 - (slash == std::string::npos ? 0 : slash + 1));
        size_t alnum = 0, digits = 0;
        for (char c : stem) alnum += isAlnum(c), digits += isDigit(c);
        if (alnum == 0) return false;
        bool save_word = false;
        for (const char* w : kSaveWords) save_word |= contains(lower(stem), w);
        if (stem.size() < 4 && digits != stem.size() && !save_word) return false;
    }
    for (const char* e : kStrongSaveExt) {
        if (ext == e) return true;
    }
    for (const char* e : kWeakSaveExt) {
        if (ext != e) continue;
        for (const char* w : kSaveWords) {
            if (contains(l, w)) return true;
        }
    }
    return false;
}

bool looksLikeKey(const std::string& s) {
    if (s.size() != 16 && s.size() != 24 && s.size() != 32) return false;
    if (startsWith(s, "_Z")) return false;
    bool digit = false, alpha = false;
    for (char c : s) {
        // Real save keys seen so far are letters and digits; '_', '.', '-' mean identifiers.
        if (!isAlnum(c) && c != '+' && c != '=' && c != '!' && c != '@' && c != '#' && c != '$' && c != '&' &&
            c != '*' && c != '^' && c != '~') {
            return false;
        }
        digit |= isDigit(c);
        alpha |= (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    if (!digit || !alpha) return false;
    // Identifier lists such as "ACHIEVEMENT_01_02" read as words, not keys.
    size_t underscores = 0;
    for (char c : s) underscores += (c == '_' || c == '.' || c == '-') ? 1 : 0;
    return underscores <= 2;
}

std::string prettyAchievementName(const std::string& id) {
    const size_t colons = id.rfind("::");
    std::string s = colons == std::string::npos ? id : id.substr(colons + 2);   // the enum value
    const std::string original = id;
    const char* prefixes[] = {"new_achievement_", "steam_achievement_", "achievements_", "achievement_",
                              "achievements.", "achievement.", "achievement", "trophies_", "trophy_",
                              "trophy.", "ach_", "ach."};
    bool stripped = true;
    while (stripped) {
        stripped = false;
        const std::string l = lower(s);
        for (const char* p : prefixes) {
            if (startsWith(l, p) && s.size() > std::strlen(p)) {
                s = s.substr(std::strlen(p));
                stripped = true;
                break;
            }
        }
    }

    // Split on separators and camelCase, then capitalise each word.
    std::vector<std::string> words;
    std::string w;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '_' || c == '.' || c == '-') {
            if (!w.empty()) words.push_back(w), w.clear();
            continue;
        }
        if (!w.empty() && isUpper(c) && !isUpper(w.back()) && !isDigit(w.back())) {
            words.push_back(w), w.clear();
        }
        if (!w.empty() && isDigit(c) && !isDigit(w.back())) words.push_back(w), w.clear();   // Cloak1 -> Cloak 1
        w.push_back(c);
    }
    if (!w.empty()) words.push_back(w);

    std::string out;
    for (const std::string& word : words) {
        std::string t = lower(word);
        if (!t.empty() && t[0] >= 'a' && t[0] <= 'z') t[0] = static_cast<char>(t[0] - ('a' - 'A'));
        if (!out.empty()) out.push_back(' ');
        out += t;
    }
    if (out.empty()) return original;
    // "NEW_ACHIEVEMENT_1_5" -> "Achievement 1 5", not just "1 5".
    if (std::none_of(out.begin(), out.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); })) {
        return "Achievement " + out;
    }
    return out;
}

std::string slugify(const std::string& s) {
    std::string out;
    for (char c : lower(s)) {
        if (isAlnum(c)) out.push_back(c);
        else if (!out.empty() && out.back() != '_') out.push_back('_');
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? "achievement" : out;
}

Analysis analyze(const std::string& decompressed_bin_path,
                 const NsoDecompressResult& layout,
                 const std::function<void(double, const std::string&)>& progress_cb) {
    Analysis a;
    if (layout.build_id_hex.size() >= 16) a.build_id = layout.build_id_hex.substr(0, 16);

    const NsoSegmentInfo* rodata = nullptr;
    const NsoSegmentInfo* data = nullptr;
    for (const auto& s : layout.segments) {
        if (s.name == ".rodata") rodata = &s;
        if (s.name == ".data") data = &s;
    }
    if (!rodata) {
        a.error = "The binary has no .rodata segment.";
        return a;
    }

    FILE* fp = std::fopen(decompressed_bin_path.c_str(), "rb");
    if (!fp) {
        a.error = "Can't open the decompressed binary: " + decompressed_bin_path;
        return a;
    }

    StringCollector col(a);
    const u64 skip_begin = rodata->output_offset + layout.dynstr.offset;
    const u64 skip_end = skip_begin + layout.dynstr.size;
    const u64 total = static_cast<u64>(rodata->decompressed_size) + (data ? data->decompressed_size : 0);

    if (progress_cb) progress_cb(0.0, "Reading strings in .rodata");
    bool ok = extractStrings(fp, *rodata, skip_begin, skip_end, col, [&](u64 done) {
        if (progress_cb && total) progress_cb(0.85 * static_cast<double>(done) / total, "Reading strings in .rodata");
    });
    if (ok && data) {
        ok = extractStrings(fp, *data, 0, 0, col, [&](u64 done) {
            if (progress_cb && total) {
                progress_cb(0.85 * static_cast<double>(rodata->decompressed_size + done) / total, "Reading strings in .data");
            }
        });
    }
    if (!ok) {
        std::fclose(fp);
        a.error = "Read error (or low memory) while reading strings from the decompressed binary.";
        return a;
    }

    if (progress_cb) progress_cb(0.9, "Reading dynamic symbols (functions)");
    readSymbols(fp, layout, *rodata, a);
    std::fclose(fp);

    // Symbols can reveal the engine too (exported C# / UE names).
    for (const auto& s : a.symbols) {
        if (contains(s.raw, "il2cpp")) col.addEngine("Unity (il2cpp)", s.name);
    }

    guessReaderImpl(a);
    if (progress_cb) progress_cb(1.0, "Done");
    a.success = true;
    return a;
}

bool writeReport(const std::string& path,
                 const std::string& game_name,
                 const std::string& game_id,
                 const NsoDecompressResult& layout,
                 const Analysis& a,
                 std::string& out_error) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) {
        out_error = "Can't write the analysis report: " + path;
        return false;
    }

    std::fprintf(fp, "TrophyScout - main analysis for TrophyNX\n");
    std::fprintf(fp, "==========================================\n");
    std::fprintf(fp, "Game      : %s (%s)\n", game_name.c_str(), game_id.c_str());
    std::fprintf(fp, "Build id  : %s (full: %s)\n", a.build_id.c_str(), layout.build_id_hex.c_str());
    std::fprintf(fp, "Engine    : ");
    if (a.engines.empty()) std::fprintf(fp, "not recognised (native?)\n");
    for (size_t i = 0; i < a.engines.size(); ++i) {
        std::fprintf(fp, "%s%s  [\"%s\"]\n", i ? "            " : "", a.engines[i].c_str(), a.engine_evidence[i].c_str());
    }
    std::fprintf(fp, "Reader    : %s - %s\n", a.reader_guess.c_str(), a.reader_reason.c_str());
    std::fprintf(fp, "Strings   : %llu read\n", static_cast<unsigned long long>(a.strings_seen));
    std::fprintf(fp, "Symbols   : %zu (%zu imported, %zu exported functions)\n\n",
                 a.symbols_total, a.symbols_imported, a.functions_exported);

    std::fprintf(fp, "What the imports say\n--------------------\n");
    if (a.features.empty()) std::fprintf(fp, "(nothing notable)\n");
    for (const auto& f : a.features) std::fprintf(fp, "- %s\n", f.c_str());

    std::fprintf(fp, "\nAchievement enums (complete lists from the game's code, with each one's number)\n");
    std::fprintf(fp, "-------------------------------------------------------------------------\n");
    if (a.achievement_enums.empty()) std::fprintf(fp, "(none)\n");
    for (const auto& e : a.achievement_enums) {
        std::fprintf(fp, "%s  (%zu, %s)\n", e.name.c_str(), e.members.size(), e.where.c_str());
        for (const auto& m : e.members) std::fprintf(fp, "  %6lld  %s\n", static_cast<long long>(m.value), m.name.c_str());
    }

    if (!a.reference_source.empty()) {
        size_t matched = 0;
        for (const auto& r : a.reference) matched += !r.found.empty();
        std::fprintf(fp, "\nReference list: %s (%zu of %zu matched in the Switch code)\n", a.reference_source.c_str(),
                     matched, a.reference.size());
        std::fprintf(fp, "------------------------------------------------------------------------\n");
        for (const auto& r : a.reference) {
            std::fprintf(fp, "  %-24s %-32s %s\n", r.id.c_str(), r.name.c_str(),
                         r.found.empty() ? "NOT FOUND" : (r.found + " (" + r.how + ")").c_str());
        }
    }

    std::fprintf(fp, "\nGame files\n----------\n");
    for (const auto& n : a.game_files_notes) std::fprintf(fp, "- %s\n", n.c_str());
    if (!a.game_files.empty()) std::fprintf(fp, "Files named after achievements / stats / saves (size, path):\n");
    for (const auto& f : a.game_files) std::fprintf(fp, "  %s\n", f.c_str());

    std::fprintf(fp, "\nNotes\n-----\n");
    for (const auto& n : a.notes) std::fprintf(fp, "- %s\n", n.c_str());

    auto section = [&](const char* title, const std::vector<FoundString>& list) {
        std::fprintf(fp, "\n%s (%zu)\n", title, list.size());
        for (size_t i = 0; title[i]; ++i) std::fputc('-', fp);
        std::fprintf(fp, "\n");
        for (const auto& s : list) {
            if (s.segment.rfind("romfs:", 0) == 0) {
                std::fprintf(fp, "%s @%s  %s\n", s.segment.c_str(), hex(s.address).c_str(), s.text.c_str());
            } else {
                std::fprintf(fp, "%-8s %s  %s\n", s.segment.c_str(), hex(s.address).c_str(), s.text.c_str());
            }
        }
    };
    section("Achievement ids (used in the draft)", a.achievement_ids);
    section("Other achievement / trophy / unlock text", a.achievement_strings);
    section("Save file hints", a.save_hints);
    section("Key candidates (16/24/32 chars; keep them off GitHub)", a.key_candidates);

    const char* cats[] = {"achievement", "crypto", "save", "sdk"};
    const char* titles[] = {"Achievement functions", "Crypto functions", "Save functions", "nn::fs imports"};
    for (int c = 0; c < 4; ++c) {
        size_t n = 0;
        for (const auto& s : a.symbols) n += s.category == cats[c] ? 1 : 0;
        std::fprintf(fp, "\n%s (%zu)\n", titles[c], n);
        for (size_t i = 0; titles[c][i]; ++i) std::fputc('-', fp);
        std::fprintf(fp, "\n");
        for (const auto& s : a.symbols) {
            if (s.category != cats[c]) continue;
            if (s.imported) std::fprintf(fp, "import     %s\n", s.name.c_str());
            else std::fprintf(fp, "%s %s%s\n", hex(s.address).c_str(), s.name.c_str(), s.function ? "" : "  (data)");
        }
    }

    if (std::fclose(fp) != 0) {
        out_error = "Failed to flush the analysis report: " + path;
        return false;
    }
    return true;
}

const RefAchievement* referenceFor(const Analysis& a, const std::string& found) {
    for (const auto& r : a.reference) {
        if (!r.found.empty() && r.found == found) return &r;
    }
    return nullptr;
}

bool writeTrophyDraft(const std::string& path,
                      const std::string& title_id_hex,
                      const std::string& game_name,
                      const Analysis& a,
                      std::string& out_error) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) {
        out_error = "Can't write the TrophyNX draft: " + path;
        return false;
    }

    std::string engines;
    for (size_t i = 0; i < a.engines.size(); ++i) engines += (i ? ", " : "") + a.engines[i];

    std::fprintf(fp, "{\n");
    std::fprintf(fp, " \"title_id\": \"%s\",\n", jsonEscape(title_id_hex).c_str());
    std::fprintf(fp, " \"name\": \"%s\",\n", jsonEscape(game_name).c_str());
    std::fprintf(fp, " \"reader\": \"%s\",\n", jsonEscape(a.reader_guess).c_str());

    // Save files: the hints without their mount name ("save:/"), at most 8.
    std::fprintf(fp, " \"save_files\": [");
    size_t written = 0;
    std::unordered_set<std::string> seen;
    for (const auto& h : a.save_hints) {
        if (written >= 8) break;
        std::string f = h.text;
        const size_t colon = f.find(":/");
        if (colon != std::string::npos) f = f.substr(colon + 2);
        while (!f.empty() && f[0] == '/') f.erase(0, 1);
        if (f.empty() || f.find('%') != std::string::npos || !seen.insert(f).second) continue;
        std::fprintf(fp, "%s\n  \"%s\"", written ? "," : "", jsonEscape(f).c_str());
        ++written;
    }
    std::fprintf(fp, "%s],\n", written ? "\n " : "");

    std::fprintf(fp, " \"_generated\": \"TrophyScout main analysis (review before use)\",\n");
    std::fprintf(fp, " \"_build_id\": \"%s\",\n", jsonEscape(a.build_id).c_str());
    std::fprintf(fp, " \"_engine\": \"%s\",\n", jsonEscape(engines.empty() ? "unknown" : engines).c_str());
    std::fprintf(fp, " \"_reader_note\": \"%s\",\n", jsonEscape(a.reader_reason).c_str());
    std::fprintf(fp, " \"achievements\": [");

    std::unordered_set<std::string> ids;
    size_t emitted = 0;
    // 1. Members of achievement enums: the game's own complete list. The number is what the game passes to its
    //    unlock function; a save or memory rule still has to be found for each.
    std::unordered_set<std::string> enum_members;
    for (const auto& e : a.achievement_enums) {
        for (const auto& m : e.members) {
            enum_members.insert(m.name);
            const RefAchievement* ref = referenceFor(a, m.name);
            const std::string pretty = ref ? ref->name : prettyAchievementName(m.name);
            const std::string base = slugify(pretty);
            std::string id = base;
            for (int n = 2; !ids.insert(id).second; ++n) id = base + "_" + std::to_string(n);
            std::fprintf(fp,
                         "%s\n  {\n"
                         "   \"id\": \"%s\",\n"
                         "   \"name\": \"%s\",\n"
                         "   \"desc\": \"%s\",\n"
                         "   \"points\": 10,%s\n"
                         "   \"rule\": {\"type\": \"count\", \"path\": \"%s\", \"target\": 1},\n"
                         "   \"_draft\": \"maybe\",%s\n"
                         "   \"_enum\": \"%s\",\n"
                         "   \"_value\": %lld\n"
                         "  }",
                         emitted ? "," : "",
                         jsonEscape(id).c_str(),
                         jsonEscape(pretty).c_str(),
                         ref ? jsonEscape(ref->desc).c_str() : "",
                         ref && ref->hidden ? " \"hidden\": true," : "",
                         jsonEscape(m.name).c_str(),
                         refNote(ref).c_str(),
                         jsonEscape(e.name).c_str(),
                         static_cast<long long>(m.value));
            ++emitted;
        }
    }
    // 2. Ids found as strings (skipped when an enum already gave them).
    for (size_t i = 0; i < a.achievement_ids.size(); ++i) {
        const FoundString& s = a.achievement_ids[i];
        if (enum_members.count(s.text)) continue;
        // "EAchievement::ACHIEVEMENT_X" (Unreal's enum member names, kept as strings): the enum gave it.
        const size_t scope = s.text.rfind("::");
        if (scope != std::string::npos &&
            (enum_members.count(s.text.substr(scope + 2)) ||
             std::any_of(a.achievement_enums.begin(), a.achievement_enums.end(),
                         [&](const AchievementEnum& e) { return e.name == s.text.substr(0, scope); }))) {
            continue;   // also its markers (EAchievement::VERIFY)
        }
        const RefAchievement* ref = referenceFor(a, s.text);
        const std::string pretty = ref ? ref->name : prettyAchievementName(s.text);
        const std::string base = slugify(pretty);
        std::string id = base;
        for (int n = 2; !ids.insert(id).second; ++n) id = base + "_" + std::to_string(n);
        std::fprintf(fp,
                     "%s\n  {\n"
                     "   \"id\": \"%s\",\n"
                     "   \"name\": \"%s\",\n"
                     "   \"desc\": \"%s\",\n"
                     "   \"points\": 10,%s\n"
                     "   \"rule\": {\"type\": \"count\", \"path\": \"%s\", \"target\": 1},\n"
                     "   \"_draft\": \"maybe\",%s\n"
                     "   \"_api\": \"%s\",\n"
                     "   \"_found_at\": \"%s %s\"\n"
                     "  }",
                     emitted ? "," : "",
                     jsonEscape(id).c_str(),
                     jsonEscape(pretty).c_str(),
                     ref ? jsonEscape(ref->desc).c_str() : "",
                     ref && ref->hidden ? " \"hidden\": true," : "",
                     jsonEscape(s.text).c_str(),
                     refNote(ref).c_str(),
                     jsonEscape(s.text).c_str(),
                     jsonEscape(s.segment).c_str(),
                     hex(s.address).c_str());
        ++emitted;
    }
    // 3. Achievements of the reference list found nowhere in the Switch code: still to find (or cut on Switch).
    for (const auto& r : a.reference) {
        if (!r.found.empty()) continue;
        const std::string base = slugify(r.name);
        std::string id = base;
        for (int n = 2; !ids.insert(id).second; ++n) id = base + "_" + std::to_string(n);
        std::fprintf(fp,
                     "%s\n  {\n"
                     "   \"id\": \"%s\",\n"
                     "   \"name\": \"%s\",\n"
                     "   \"desc\": \"%s\",\n"
                     "   \"points\": 10,%s\n"
                     "   \"rule\": {\"type\": \"count\", \"path\": \"?\", \"target\": 1},\n"
                     "   \"_draft\": \"not found in the Switch code\",\n"
                     "   \"_ref\": \"%s\"\n"
                     "  }",
                     emitted ? "," : "", jsonEscape(id).c_str(), jsonEscape(r.name).c_str(), jsonEscape(r.desc).c_str(),
                     r.hidden ? " \"hidden\": true," : "", jsonEscape(r.id).c_str());
        ++emitted;
    }
    std::fprintf(fp, "%s]\n}\n", emitted ? "\n " : "");

    if (std::fclose(fp) != 0) {
        out_error = "Failed to flush the TrophyNX draft: " + path;
        return false;
    }
    return true;
}

} // namespace analyzer
