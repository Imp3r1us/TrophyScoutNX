#include "engines.h"

#include "il2cpp.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace engines {

using analyzer::StringCollector;

namespace {

constexpr size_t kChunk = 1024 * 1024;
constexpr u64 kMaxTextFile = 16ull * 1024 * 1024;
constexpr u64 kMaxPck = 256ull * 1024 * 1024;
constexpr u64 kMaxMetadata = 256ull * 1024 * 1024;
constexpr size_t kMaxInteresting = 200;

u32 rd32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

bool contains(const std::string& s, const char* n) { return s.find(n) != std::string::npos; }

bool endsWith(const std::string& s, const char* suf) {
    const size_t n = std::strlen(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

std::string baseName(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool achievementNamed(const std::string& lower_path) {
    const std::string b = baseName(lower_path);
    return contains(b, "achiev") || contains(b, "achiv") || contains(b, "troph") || contains(b, "steamstat") || contains(b, "medal");
}

bool interestingName(const std::string& lower_path) {
    const std::string b = baseName(lower_path);
    const char* words[] = {"achiev", "troph", "steam", "stats", "unlock", "reward", "progress", "save",
                           "record", "medal", "award", "challenge", "goal", "milestone"};
    for (const char* w : words) {
        if (contains(b, w)) return true;
    }
    return false;
}

bool textExtension(const std::string& lower_path) {
    const char* exts[] = {".json", ".xml", ".txt", ".csv", ".tsv", ".ini", ".cfg", ".lua", ".yaml", ".yml",
                          ".js", ".tres", ".tscn", ".gd", ".plist", ".properties"};
    for (const char* e : exts) {
        if (endsWith(lower_path, e)) return true;
    }
    return false;
}

class Budget {
public:
    u64 left() const { return kScanBudget - used_; }
    bool take(u64 n) {
        if (used_ + n > kScanBudget) return false;
        used_ += n;
        return true;
    }
    u64 used() const { return used_; }

private:
    u64 used_ = 0;
};

// Printable ASCII and UTF-16LE runs (>= 4 chars) of a file, streamed. on_run(text, offset).
bool scanRuns(const GameFiles& gf, const GameFile& f, u64 max_bytes,
              const std::function<void(const std::string&, u64)>& on_run) {
    const u64 total = std::min(f.size, max_bytes);
    std::vector<u8> buf(kChunk);
    std::string ascii;
    u64 ascii_start = 0;
    std::string wide[2];
    u64 wide_start[2] = {0, 0};

    auto flushA = [&]() {
        if (ascii.size() >= 4) on_run(ascii, ascii_start);
        ascii.clear();
    };
    auto flushW = [&](int k) {
        if (wide[k].size() >= 4) on_run(wide[k], wide_start[k]);
        wide[k].clear();
    };

    u8 prev = 0, prev2 = 0;
    for (u64 off = 0; off < total;) {
        const size_t n = static_cast<size_t>(std::min<u64>(kChunk, total - off));
        if (!gf.read(f, off, buf.data(), n)) return false;
        for (size_t i = 0; i < n; ++i) {
            const u64 pos = off + i;
            const u8 c = buf[i];
            if (c >= 0x20 && c < 0x7F && ascii.size() < 512) {
                if (ascii.empty()) ascii_start = pos;
                ascii.push_back(static_cast<char>(c));
            } else {
                flushA();
            }
            // UTF-16LE: (printable, 0) pairs; two machines for the two alignments.
            if (pos > 0) {
                const int k = static_cast<int>(pos & 1);
                const bool starts_ok = !wide[k].empty() || prev2 < 0x20 || prev2 >= 0x7F || pos < 2;
                if (c == 0 && prev >= 0x20 && prev < 0x7F && starts_ok && wide[k].size() < 512) {
                    if (wide[k].empty()) wide_start[k] = pos - 1;
                    wide[k].push_back(static_cast<char>(prev));
                } else {
                    flushW(k);
                }
            }
            prev2 = prev;
            prev = c;
        }
        off += n;
    }
    flushA();
    flushW(0);
    flushW(1);
    return true;
}

bool isIdChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.' || c == '-';
}

// Tokens of a line from an achievement table that look like ids: CONSTANT_CASE, snake_case with a digit, ...
void idTokens(const std::string& run, const std::function<void(const std::string&)>& on_token) {
    size_t i = 0;
    while (i < run.size()) {
        while (i < run.size() && !isIdChar(run[i])) ++i;
        size_t j = i;
        while (j < run.size() && isIdChar(run[j])) ++j;
        size_t k = j;
        while (k > i && (run[k - 1] == '.' || run[k - 1] == '-' || run[k - 1] == '_')) --k;   // "remaining."
        if (k - i >= 3 && k - i <= 64) {
            const std::string t = run.substr(i, k - i);
            bool upper = false, lower_c = false, digit = false, sep = false;
            for (char c : t) {
                upper |= c >= 'A' && c <= 'Z';
                lower_c |= c >= 'a' && c <= 'z';
                digit |= c >= '0' && c <= '9';
                sep |= c == '_' || c == '-' || c == '.';
            }
            bool under = false, same = true;
            for (char c : t) {
                under |= c == '_';
                same &= c == t[0];
            }
            // ids have '_' or digits: BEAT_CHAPTER_1, ach12; not prose (NAMES, kazan., WWWWW)
            const bool constant = upper && !lower_c && (under || (digit && t.size() >= 4));
            const bool snake = under && (digit || lower_c) && !contains(t, "..");
            if (same) {
                i = j;
                continue;
            }
            const std::string l = lower(t);
            const bool keyword = l == "true" || l == "false" || l == "null" || l == "name" || l == "desc" ||
                                 l == "description" || l == "icon" || l == "hidden" || l == "points" || l == "id";
            if ((constant || snake) && !keyword) on_token(t);
        }
        i = j;
    }
}

// Quoted values of a text file ("Shrug It Off"): achievement names / descriptions, for the draft's names.
void quotedValues(const std::string& run, const std::function<void(const std::string&)>& on_value) {
    for (size_t i = 0; i < run.size(); ++i) {
        if (run[i] != '"') continue;
        const size_t j = run.find('"', i + 1);
        if (j == std::string::npos) break;
        const std::string v = run.substr(i + 1, j - i - 1);
        const size_t after = run.find_first_not_of(' ', j + 1);
        const bool is_key = after != std::string::npos && run[after] == ':';
        bool letters = false;
        for (char c : v) letters |= (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!is_key && letters && v.size() >= 3 && v.size() <= 48 && v.find('\\') == std::string::npos) on_value(v);
        i = j;
    }
}

bool thirdParty(const std::string& lower_path) {
    const std::string b = baseName(lower_path);
    return b.rfind("steam_api", 0) == 0 || b == "steam_appid.txt" || b.rfind("galaxy", 0) == 0 ||
           b.rfind("eossdk", 0) == 0 || endsWith(b, ".dll") || endsWith(b, ".so");
}

bool englishPath(const std::string& p) {
    return contains(p, "/eng/") || contains(p, "/en/") || contains(p, "/en-us/") || contains(p, "/en_us/") ||
           contains(p, "/english/") || contains(p, "_en.") || contains(p, "_eng.") || contains(p, ".en.");
}

// Files present once per language (localization/<lang>/achievements.json): only the English one is read.
class LanguageCopies {
public:
    explicit LanguageCopies(const GameFiles& gf) {
        for (const auto& f : gf.files) {
            const std::string l = lower(f.path);
            auto& e = names_[baseName(l)];
            ++e.first;
            e.second |= englishPath(l);
        }
    }
    bool otherLanguage(const std::string& lower_path) const {
        if (englishPath(lower_path)) return false;
        const auto it = names_.find(baseName(lower_path));
        return it != names_.end() && it->second.first >= 3 && it->second.second;
    }

private:
    std::unordered_map<std::string, std::pair<size_t, bool>> names_;
};

void detectEnginesFromFiles(const GameFiles& gf, StringCollector& col) {
    for (const auto& f : gf.files) {
        const std::string l = lower(f.path);
        if (endsWith(l, "/global-metadata.dat")) col.addEngine("Unity (il2cpp)", f.path);
        else if (endsWith(l, "/managed/assembly-csharp.dll")) col.addEngine("Unity (Mono)", f.path);
        else if (endsWith(l, "/data.win") || endsWith(l, "/game.win")) col.addEngine("GameMaker", f.path);
        else if (endsWith(l, ".pak") || endsWith(l, ".utoc")) col.addEngine("Unreal Engine", f.path);
        else if (endsWith(l, ".pck")) col.addEngine("Godot", f.path);
        else if (endsWith(l, ".rpa") || endsWith(l, ".rpyc")) col.addEngine("Ren'Py", f.path);
        else if (endsWith(l, "/data/system.json") && contains(l, "www")) col.addEngine("RPG Maker", f.path);
    }
}

u64 budgetLeft(const Budget& b) { return b.left(); }

// Short numbered ids (Blasphemous: AC01..AC46; TR05, ACH_12): prefix + 1-3 digits. Alone "AC44" could be anything,
// so they only count as a series of at least 5 with the same prefix.
std::string seriesPrefix(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) ++i;
    std::string p = lower(s.substr(0, i));
    size_t j = i;
    if (j < s.size() && (s[j] == '_' || s[j] == '-')) ++j;
    const size_t digits = s.size() - j;
    if (digits < 1 || digits > 3) return std::string();
    for (size_t k = j; k < s.size(); ++k) {
        if (s[k] < '0' || s[k] > '9') return std::string();
    }
    const char* ok[] = {"ac", "ach", "achv", "achievement", "trophy", "tr", "tro", "trp", "troph"};
    for (const char* o : ok) {
        if (p == o) return p;
    }
    return std::string();
}

std::vector<std::string> numberedSeriesImpl(const std::vector<std::string>& strs) {
    std::unordered_map<std::string, std::vector<std::string>> by_prefix;
    for (const auto& s : strs) {
        const std::string p = seriesPrefix(s);
        if (p.empty()) continue;
        auto& v = by_prefix[p];
        if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
    }
    std::vector<std::string> out;
    for (auto& kv : by_prefix) {
        if (kv.second.size() < 5) continue;
        std::sort(kv.second.begin(), kv.second.end());
        out.insert(out.end(), kv.second.begin(), kv.second.end());
    }
    return out;
}

} // namespace

std::vector<std::string> il2cppStrings(const std::vector<u8>& m, std::string& why) {
    std::vector<std::string> out;
    if (m.size() < 0x100 || rd32(m.data()) != 0xFAB11BAFu) {
        why = "not an il2cpp metadata file";
        return out;
    }
    const u32 lit_off = rd32(&m[8]), lit_size = rd32(&m[12]);
    const u32 data_off = rd32(&m[16]), data_size = rd32(&m[20]);
    const u32 str_off = rd32(&m[24]), str_size = rd32(&m[28]);
    const u64 n = m.size();

    // Identifiers (type, field, method names): NUL-separated.
    if (static_cast<u64>(str_off) + str_size <= n) {
        std::string cur;
        for (u32 i = 0; i < str_size; ++i) {
            const char c = static_cast<char>(m[str_off + i]);
            if (c == 0) {
                if (cur.size() >= 3) out.push_back(cur);
                cur.clear();
            } else if (cur.size() < 512) {
                cur.push_back(c);
            }
        }
    } else {
        why += "identifier table out of range; ";
    }

    // String literals: {length, data index} pairs into the literal data.
    if (static_cast<u64>(lit_off) + lit_size <= n && static_cast<u64>(data_off) + data_size <= n) {
        for (u32 i = 0; i + 8 <= lit_size; i += 8) {
            const u32 len = rd32(&m[lit_off + i]);
            const u32 idx = rd32(&m[lit_off + i + 4]);
            if (len == 0 || len > 4096 || static_cast<u64>(idx) + len > data_size) continue;
            out.emplace_back(reinterpret_cast<const char*>(&m[data_off + idx]), len);
        }
    } else {
        why += "string literal table out of range (newer metadata version?); ";
    }
    return out;
}


size_t addAchievementEnums(const std::vector<Il2cppEnum>& enums, const std::string& where, Analysis& a) {
    size_t kept = 0;
    for (const auto& e : enums) {
        if (!analyzer::isAchievementEnumName(e.name) && !analyzer::isAchievementEnumName(e.ns)) continue;
        AchievementEnum ae;
        ae.name = e.ns.empty() ? e.name : e.ns + "." + e.name;
        ae.where = where;
        for (const auto& mbr : e.members) {
            if (!analyzer::isSentinelMember(mbr.name)) ae.members.push_back(mbr);
        }
        if (ae.members.size() >= 2 && a.achievement_enums.size() < 32) {
            a.achievement_enums.push_back(std::move(ae));
            ++kept;
        }
    }
    return kept;
}

std::vector<Il2cppEnum> il2cppEnums(const std::vector<u8>& m, std::string& why) {
    std::vector<Il2cppEnum> out;
    il2cpp::Metadata md;
    if (!md.load(m, why)) return out;
    for (auto& e : md.enums()) {
        Il2cppEnum x;
        x.ns = std::move(e.ns);
        x.name = std::move(e.name);
        for (auto& mbr : e.members) x.members.push_back(EnumMember{std::move(mbr.name), mbr.value});
        out.push_back(std::move(x));
    }
    return out;
}

std::vector<std::string> numberedSeries(const std::vector<std::string>& strs) { return numberedSeriesImpl(strs); }

std::vector<std::string> gameMakerStrings(const GameFiles& gf, const GameFile& f, std::string& why) {
    std::vector<std::string> out;
    u8 h[8];
    if (f.size < 16 || !gf.read(f, 0, h, 8) || std::memcmp(h, "FORM", 4) != 0) {
        why = "not a GameMaker FORM file";
        return out;
    }
    // Walk the chunks to STRG: u32 count, count absolute offsets, each to {u32 length, chars, NUL}.
    for (u64 off = 8; off + 8 <= f.size;) {
        u8 ch[8];
        if (!gf.read(f, off, ch, 8)) break;
        const u64 size = rd32(ch + 4);
        if (std::memcmp(ch, "STRG", 4) == 0) {
            if (size > 512ull * 1024 * 1024 || off + 8 + size > f.size) {
                why = "STRG chunk out of range";
                return out;
            }
            std::vector<u8> d(static_cast<size_t>(size));
            if (!gf.read(f, off + 8, d.data(), d.size())) {
                why = "can't read STRG";
                return out;
            }
            const u32 count = size >= 4 ? rd32(d.data()) : 0;
            for (u32 i = 0; i < count && 4 + (i + 1) * 4ull <= size; ++i) {
                const u64 abs = rd32(&d[4 + i * 4]);
                if (abs < off + 8 || abs + 4 > off + 8 + size) continue;
                const u64 rel = abs - (off + 8);
                const u32 len = rd32(&d[rel]);
                if (len == 0 || len > 4096 || rel + 4 + len > size) continue;
                out.emplace_back(reinterpret_cast<const char*>(&d[rel + 4]), len);
            }
            return out;
        }
        off += 8 + size;
    }
    why = "no STRG chunk";
    return out;
}

void scanGameFiles(const GameFiles& gf, Analysis& a, const std::function<void(double, const std::string&)>& progress,
                   const std::string& dump_dir) {
    StringCollector col(a);
    Budget budget;
    detectEnginesFromFiles(gf, col);

    const size_t before_ids = a.achievement_ids.size();
    const size_t before_texts = a.achievement_strings.size();
    a.game_files_notes.push_back("Game files: " + std::to_string(gf.files.size()) + " (" + gf.how + ")");

    // Files whose names say achievements / stats / saves: listed, and scanned if small or text.
    std::vector<const GameFile*> to_scan;
    const LanguageCopies languages(gf);
    for (const auto& f : gf.files) {
        const std::string l = lower(f.path);
        if (!interestingName(l)) continue;
        if (a.game_files.size() < kMaxInteresting) {
            char sz[32];
            std::snprintf(sz, sizeof(sz), "%10llu  ", static_cast<unsigned long long>(f.size));
            a.game_files.push_back(sz + f.path);
        }
        if (f.size <= kMaxTextFile && !thirdParty(l) && !languages.otherLanguage(l)) to_scan.push_back(&f);
    }

    auto scanFile = [&](const GameFile& f, u64 cap, bool achievement_table) {
        const std::string where = "romfs:" + f.path;
        if (!budget.take(std::min(f.size, cap))) {
            a.game_files_notes.push_back("Scan budget reached before " + f.path);
            return;
        }
        scanRuns(gf, f, cap, [&](const std::string& run, u64 off) {
            col.onString(run, where, off, off);
            if (achievement_table) {
                idTokens(run, [&](const std::string& t) { col.onIdCandidate(t, where, off); });
                quotedValues(run, [&](const std::string& v) { col.onAchievementText(v, where, off); });
            }
        });
    };

    // 1. Unity il2cpp: global-metadata.dat
    for (const auto& f : gf.files) {
        const std::string l = lower(f.path);
        if (!endsWith(l, "/global-metadata.dat")) continue;
        if (progress) progress(0.1, "Unity: reading global-metadata.dat");
        if (f.size > kMaxMetadata || !budget.take(f.size)) {
            a.game_files_notes.push_back("global-metadata.dat too big to read");
            continue;
        }
        std::vector<u8> m(static_cast<size_t>(f.size));
        if (!gf.read(f, 0, m.data(), m.size())) {
            a.game_files_notes.push_back("Can't read " + f.path);
            continue;
        }
        std::string why;
        const auto strs = il2cppStrings(m, why);
        const u32 version = m.size() >= 8 ? rd32(&m[4]) : 0;
        a.game_files_notes.push_back("Unity il2cpp metadata v" + std::to_string(version) + ": " +
                                     std::to_string(strs.size()) + " names and literals" +
                                     (why.empty() ? "" : " (" + why.substr(0, why.size() - 2) + ")"));
        const std::string where = "romfs:" + f.path;
        for (const auto& s : strs) col.onString(s, where, 0, 0);
        const auto series = numberedSeries(strs);
        for (const auto& s : series) col.onIdCandidate(s, where, 0);
        if (!series.empty()) {
            a.game_files_notes.push_back("Unity il2cpp: " + std::to_string(series.size()) + " numbered ids (" +
                                         series.front() + " .. " + series.back() + ")");
        }

        // Enums named after achievements (TrophyId, AchievementType...): the complete list, with numbers.
        std::string ewhy;
        const auto enums = il2cppEnums(m, ewhy);
        const size_t kept = addAchievementEnums(enums, where, a);
        a.game_files_notes.push_back("Unity il2cpp: " + std::to_string(enums.size()) + " enums, " +
                                     std::to_string(kept) + " named after achievements" +
                                     (ewhy.empty() ? "" : " (" + ewhy + ")"));
        if (!dump_dir.empty()) {
            const std::string out_path = dump_dir + "/global-metadata.dat";
            FILE* fp = std::fopen(out_path.c_str(), "wb");
            const bool ok = fp && std::fwrite(m.data(), 1, m.size(), fp) == m.size();
            if (fp) std::fclose(fp);
            a.game_files_notes.push_back(ok ? "Saved a copy: " + out_path : "Couldn't save " + out_path);
        }
        if (strs.empty()) {
            scanRuns(gf, f, kMaxMetadata, [&](const std::string& run, u64 off) { col.onString(run, where, off, off); });
        }
    }

    // 2. Unity Mono: the game's own assemblies (identifiers + UTF-16 user strings).
    for (const auto& f : gf.files) {
        const std::string l = lower(f.path);
        if (!contains(l, "/managed/assembly-csharp")) continue;
        if (progress) progress(0.3, "Unity: reading " + baseName(f.path));
        scanFile(f, kMaxPck, false);
        a.game_files_notes.push_back("Unity Mono: scanned " + f.path);
    }

    // 2b. Unity serialized files (resources.assets, sharedassets*.assets, level*): ScriptableObjects such as an
    // "Achievements" asset keep their ids as plain strings. Largest share of the budget, read last among Unity.
    {
        std::vector<const GameFile*> assets;
        for (const auto& f : gf.files) {
            const std::string l = lower(f.path);
            if (!contains(l, "/data/")) continue;
            const std::string b = baseName(l);
            if (endsWith(b, ".assets") || b.rfind("level", 0) == 0 || b == "globalgamemanagers" ||
                b == "resources.resource" || endsWith(b, ".bundle")) {
                if (!endsWith(b, ".ress")) assets.push_back(&f);
            }
        }
        std::sort(assets.begin(), assets.end(), [](const GameFile* x, const GameFile* y) { return x->size < y->size; });
        size_t done = 0;
        for (const GameFile* f : assets) {
            if (progress) progress(0.35, "Unity: scanning " + baseName(f->path));
            if (f->size + 64ull * 1024 * 1024 > budgetLeft(budget)) break;   // keep some for step 6
            scanFile(*f, f->size, false);
            ++done;
        }
        if (!assets.empty()) {
            a.game_files_notes.push_back("Unity assets: scanned " + std::to_string(done) + " of " +
                                         std::to_string(assets.size()) + " serialized files (smallest first)");
        }
    }

    // 3. GameMaker: STRG of data.win / game.win
    for (const auto& f : gf.files) {
        const std::string l = lower(f.path);
        if (!endsWith(l, "/data.win") && !endsWith(l, "/game.win")) continue;
        if (progress) progress(0.45, "GameMaker: reading the strings of " + baseName(f.path));
        std::string why;
        const auto strs = gameMakerStrings(gf, f, why);
        a.game_files_notes.push_back("GameMaker " + baseName(f.path) + ": " + std::to_string(strs.size()) +
                                     " strings" + (why.empty() ? "" : " (" + why + ")"));
        const std::string where = "romfs:" + f.path;
        for (const auto& s : strs) col.onString(s, where, 0, 0);
        // Bytecode: the game's own unlock script and the ids its calls pass (the VM runner's hook needs them).
        if (a.gm_script.index < 0) {
            if (progress) progress(0.47, "GameMaker: reading the scripts of " + baseName(f.path));
            a.gm_script = gmvm::findUnlockScript(f.size, [&](u64 off, void* buf, size_t n) { return gf.read(f, off, buf, n); });
            a.game_files_notes.push_back(
                "GameMaker " + baseName(f.path) + " scripts: " +
                (a.gm_script.found() ? a.gm_script.name + " (script " + std::to_string(a.gm_script.index) + ") called with " +
                                           std::to_string(a.gm_script.ids.size()) + " ids"
                                     : a.gm_script.why));
        }
    }

    // 4. Godot packs
    for (const auto& f : gf.files) {
        if (!endsWith(lower(f.path), ".pck")) continue;
        if (progress) progress(0.6, "Godot: scanning " + baseName(f.path));
        scanFile(f, kMaxPck, false);
        a.game_files_notes.push_back("Godot: scanned " + f.path + (f.size > kMaxPck ? " (first 256 MB)" : ""));
    }

    // 5. Unreal: names live in the paks, usually Oodle-compressed and often AES-encrypted.
    size_t paks = 0;
    for (const auto& f : gf.files) paks += endsWith(lower(f.path), ".pak") || endsWith(lower(f.path), ".utoc");
    if (paks) {
        a.game_files_notes.push_back("Unreal: " + std::to_string(paks) + " pak / IoStore file(s), not read here "
                                     "(Oodle, often AES): copy them to a PC; the key candidates may be the AES key");
    }

    // 6. Files named after achievements / stats / saves
    if (progress) progress(0.8, "Scanning achievement / save files");
    for (const GameFile* f : to_scan) {
        const std::string l = lower(f->path);
        scanFile(*f, kMaxTextFile, achievementNamed(l) && textExtension(l));
    }

    a.game_files_notes.push_back("Found in the game's files: " +
                                 std::to_string(a.achievement_ids.size() - before_ids) + " achievement ids, " +
                                 std::to_string(a.achievement_strings.size() - before_texts) + " other texts; " +
                                 (budget.used() >= 1024 * 1024 ? std::to_string(budget.used() / (1024 * 1024)) + " MB"
                                                                  : std::to_string(budget.used() / 1024) + " KB") +
                                 " scanned");
    if (progress) progress(1.0, "Done");
}

} // namespace engines
