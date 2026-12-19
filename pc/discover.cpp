#include "discover.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace scout {

namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n' || s[b - 1] == '\0')) --b;
    return s.substr(a, b - a);
}

std::string upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    }
    return s;
}

std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    return a.back() == '/' || a.back() == '\\' ? a + b : a + "/" + b;
}

bool isDir(const std::string& p) {
    std::error_code ec;
    return fs::is_directory(fs::u8path(p), ec);
}

std::string firstFile(const std::string& dir, std::initializer_list<const char*> names) {
    for (const char* n : names) {
        const std::string p = join(dir, n);
        if (fileExists(p)) return p;
    }
    return "";
}

// Streams a file through FNV-1a.
u64 hashFile(const std::string& path, u64 h, u64& size) {
    size = 0;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return h;
    char buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) {
        for (size_t i = 0; i < n; ++i) {
            h ^= static_cast<unsigned char>(buf[i]);
            h *= 1099511628211ull;
        }
        size += n;
    }
    std::fclose(f);
    return h;
}

std::string hex64(u64 v) {
    char b[17];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
    return b;
}

bool hasMain(const std::string& dir) {
    return !firstFile(dir, {"main_copy.nso", "main", "main.nso", "exefs/main"}).empty();
}

void identify(GameInput& g, const DiscoverOptions& o) {
    g.main_path = firstFile(g.dir, {"main_copy.nso", "main", "main.nso", "exefs/main"});
    g.main_format = g.main_path.empty() ? "missing" : mainFormat(g.main_path);
    g.metadata_path = firstFile(g.dir, {"global-metadata.dat"});
    g.metadata_mem_path = firstFile(g.dir, {"global-metadata.mem.dat"});
    if (!g.metadata_mem_path.empty()) {
        std::string marker;
        if (readFile(join(g.dir, "global-metadata.mem.build"), marker, 4096)) g.metadata_mem_build = trim(marker);
    }
    if (isDir(join(g.dir, "romfs"))) g.romfs_dir = join(g.dir, "romfs");
    g.nacp_path = firstFile(g.dir, {"control.nacp", "control/control.nacp"});
    g.info_path = firstFile(g.dir, {"info.txt"});
    g.events_path = firstFile(g.dir, {"events.txt"});
    g.validation_path = firstFile(g.dir, {"validation.txt"});
    g.observations_path = firstFile(g.dir, {"observations.txt"});
    g.hook_info_path = firstFile(g.dir, {"hook.txt"});
    if (isDir(join(g.dir, "saves"))) g.saves_dir = join(g.dir, "saves");
    if (fileExists(join(g.dir, "list.txt"))) g.list_paths.push_back(join(g.dir, "list.txt"));
    if (isDir(join(g.dir, "lists"))) {
        for (const auto& f : listFiles(join(g.dir, "lists"), false)) {
            if (f.size() > 4 && f.compare(f.size() - 4, 4, ".txt") == 0) g.list_paths.push_back(join(join(g.dir, "lists"), f));
        }
    }

    // Identity, most reliable first: the user's info.txt, the game's control.nacp, the folder named after the title id.
    if (!g.info_path.empty()) {
        std::string t;
        readFile(g.info_path, t, 1 << 16);
        size_t pos = 0;
        while (pos <= t.size()) {
            size_t nl = t.find('\n', pos);
            if (nl == std::string::npos) nl = t.size();
            const std::string l = trim(t.substr(pos, nl - pos));
            pos = nl + 1;
            const size_t c = l.find(':');
            if (l.empty() || l[0] == '#' || c == std::string::npos) continue;
            const std::string k = trim(l.substr(0, c)), v = trim(l.substr(c + 1));
            if (v.empty()) continue;
            if (k == "title_id" && isTitleId(v)) {
                g.title_id = upper(v);
                g.identified_by.push_back({"info.txt title_id", g.title_id, g.info_path});
            } else if (k == "title") {
                g.title = v;
                g.identified_by.push_back({"info.txt title", v, g.info_path});
            } else if (k == "version") {
                g.version = v;
            } else if (k == "steam_appid") {
                g.steam_appid = v;
                g.identified_by.push_back({"info.txt steam_appid", v, g.info_path});
            }
        }
    }
    if (!g.nacp_path.empty()) {
        std::string bytes, title, version, owner;
        if (readFile(g.nacp_path, bytes, 0x10000) && parseNacp(bytes, title, version, owner)) {
            if (g.title.empty() && !title.empty()) {
                g.title = title;
                g.identified_by.push_back({"control.nacp title", title, g.nacp_path});
            }
            if (g.version.empty()) g.version = version;
            if (!owner.empty()) {
                g.identified_by.push_back({"control.nacp save owner id", owner, g.nacp_path});
                if (g.title_id.empty()) g.title_id = owner;
            }
        }
    }
    if (isTitleId(g.folder)) {
        g.identified_by.push_back({"folder name", upper(g.folder), g.dir});
        if (g.title_id.empty()) g.title_id = upper(g.folder);
        else if (g.title_id != upper(g.folder)) {
            g.identified_by.push_back({"conflict", "folder " + upper(g.folder) + " vs " + g.title_id, g.dir});
        }
    }
    if (g.main_format == "nso") {
        FILE* f = std::fopen(g.main_path.c_str(), "rb");
        unsigned char h[0x60];
        if (f && std::fread(h, 1, sizeof(h), f) == sizeof(h)) {
            static const char kHex[] = "0123456789ABCDEF";
            for (int i = 0x40; i < 0x60; ++i) {
                g.build_id += kHex[h[i] >> 4];
                g.build_id += kHex[h[i] & 15];
            }
            g.identified_by.push_back({"main build id", g.build_id.substr(0, 16), g.main_path});
        }
        if (f) std::fclose(f);
    }

    const std::string key = !g.title_id.empty() ? g.title_id : !g.build_id.empty() ? "BUILD-" + g.build_id.substr(0, 16) : g.folder;
    g.id = key;
    for (char& c : g.id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.')) c = '_';
    }
    if (!o.events_dir.empty() && g.events_path.empty()) {
        const std::string p = join(o.events_dir, g.id + ".txt");
        if (fileExists(p)) g.events_path = p;
    }
    if (!o.saves_dir.empty() && g.saves_dir.empty() && isDir(join(o.saves_dir, g.id))) g.saves_dir = join(o.saves_dir, g.id);
    if (!o.validation_dir.empty() && g.validation_path.empty()) {
        const std::string p = join(o.validation_dir, g.id + ".txt");
        if (fileExists(p)) g.validation_path = p;
    }

    if (g.main_format == "nso") {
        g.eligible = true;
    } else if (g.main_format == "missing") {
        g.why_not = "no main (main_copy.nso, main, main.nso or exefs/main) in the folder";
    } else if (g.main_format == "nca") {
        g.why_not = "main is still in an NCA: decrypt it first (TrophyScout on the console writes work/<TID>/main_copy.nso)";
    } else if (g.main_format == "nro") {
        g.why_not = "main is an NRO (homebrew format), not a game's NSO";
    } else if (g.main_format == "elf") {
        g.why_not = "main is an ELF: build an NSO from it (elf2nso) to analyze it";
    } else {
        g.why_not = "main is not an NSO (no NSO0 magic): unsupported or corrupted";
    }
}

} // namespace

bool fileExists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(fs::u8path(path), ec);
}

bool readFile(const std::string& path, std::string& out, size_t max_bytes) {
    out.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[1 << 16];
    for (size_t n; out.size() < max_bytes && (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    std::fclose(f);
    if (out.size() > max_bytes) out.resize(max_bytes);
    return true;
}

bool writeFile(const std::string& path, const std::string& data) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (std::fclose(f) != 0 || !ok) return false;
    fs::rename(fs::u8path(tmp), p, ec);   // whole file or nothing: an interrupted run leaves no half report
    return !ec;
}

u64 fnv1a64(const std::string& s, u64 h) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<std::string> listFiles(const std::string& dir, bool recursive) {
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path root = fs::u8path(dir);
    if (recursive) {
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file(ec)) out.push_back(fs::relative(it->path(), root, ec).generic_u8string());
        }
    } else {
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file(ec)) out.push_back(it->path().filename().u8string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool isTitleId(const std::string& s) {
    if (s.size() != 16) return false;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

std::string mainFormat(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return "missing";
    unsigned char h[0x20] = {};
    const size_t n = std::fread(h, 1, sizeof(h), f);
    std::fclose(f);
    if (n >= 4 && std::memcmp(h, "NSO0", 4) == 0) return "nso";
    if (n >= 0x14 && std::memcmp(h + 0x10, "NRO0", 4) == 0) return "nro";
    if (n >= 4 && std::memcmp(h, "\x7f" "ELF", 4) == 0) return "elf";
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".nca") == 0) return "nca";
    return "unknown";
}

bool parseNacp(const std::string& b, std::string& title, std::string& version, std::string& owner_tid) {
    if (b.size() < 0x3080) return false;
    for (int lang = 0; lang < 16 && title.empty(); ++lang) {
        title = trim(std::string(b.data() + lang * 0x300, strnlen(b.data() + lang * 0x300, 0x200)));
    }
    version = trim(std::string(b.data() + 0x3060, strnlen(b.data() + 0x3060, 0x10)));
    u64 owner = 0;
    std::memcpy(&owner, b.data() + 0x3078, 8);   // SaveDataOwnerId: the title id for most games
    if (owner) {
        char t[17];
        std::snprintf(t, sizeof(t), "%016llX", static_cast<unsigned long long>(owner));
        owner_tid = t;
    }
    return !title.empty() || !version.empty() || owner;
}

std::vector<GameInput> discover(const DiscoverOptions& o, std::vector<std::string>& warnings) {
    std::vector<GameInput> out;
    if (!isDir(o.input)) {
        warnings.push_back("input folder not found: " + o.input);
        return out;
    }
    std::vector<std::string> dirs;
    if (hasMain(o.input)) {
        dirs.push_back(o.input);
    } else {
        std::error_code ec;
        for (fs::directory_iterator it(fs::u8path(o.input), ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().u8string();
            if (!it->is_directory(ec) || name.empty() || name[0] == '.') continue;
            dirs.push_back(it->path().generic_u8string());
        }
        std::sort(dirs.begin(), dirs.end());
    }
    for (const auto& d : dirs) {
        GameInput g;
        g.dir = d;
        g.folder = fs::u8path(d).filename().u8string();
        if (g.folder.empty() || g.folder == ".") g.folder = fs::absolute(fs::u8path(d)).filename().u8string();
        identify(g, o);
        out.push_back(g);
    }
    // Two folders for the same id: keep both, under distinct ids, and say so.
    for (size_t i = 0; i < out.size(); ++i) {
        for (size_t j = i + 1; j < out.size(); ++j) {
            if (out[j].id != out[i].id) continue;
            warnings.push_back("two folders identify as " + out[i].id + ": " + out[i].dir + " and " + out[j].dir +
                               " (the second is reported as " + out[i].id + "~" + out[j].folder + ")");
            out[j].id += "~" + out[j].folder;
        }
    }
    return out;
}

std::string fingerprint(const GameInput& g, const std::vector<std::string>& extra_files, const std::string& tool_version) {
    u64 h = fnv1a64(tool_version);
    std::vector<std::string> files = {g.main_path, g.metadata_path, g.metadata_mem_path, g.nacp_path, g.info_path,
                                      g.events_path, g.validation_path, g.observations_path, g.hook_info_path};
    files.insert(files.end(), g.list_paths.begin(), g.list_paths.end());
    files.insert(files.end(), extra_files.begin(), extra_files.end());
    if (!g.metadata_mem_path.empty()) h = fnv1a64(g.metadata_mem_build, h);
    for (const auto& f : files) {
        if (f.empty()) continue;
        u64 size = 0;
        h = fnv1a64(f, h);
        h = hashFile(f, h, size);
        h = fnv1a64(std::to_string(size), h);
    }
    // Saves: content. RomFS: names, sizes and times (can be gigabytes).
    if (!g.saves_dir.empty()) {
        for (const auto& f : listFiles(g.saves_dir, true)) {
            u64 size = 0;
            h = fnv1a64(f, h);
            h = hashFile(join(g.saves_dir, f), h, size);
        }
    }
    if (!g.romfs_dir.empty()) {
        std::error_code ec;
        for (const auto& f : listFiles(g.romfs_dir, true)) {
            const fs::path p = fs::u8path(join(g.romfs_dir, f));
            h = fnv1a64(f + ":" + std::to_string(fs::file_size(p, ec)) + ":" +
                            std::to_string(fs::last_write_time(p, ec).time_since_epoch().count()),
                        h);
        }
    }
    return hex64(h);
}

} // namespace scout
