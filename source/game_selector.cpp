#include "game_selector.h"

#include "applog.h"
#include "exefs.h"
#include "nacp_title.h"

#include <switch.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <sys/stat.h>

namespace selector {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool endsWithInsensitive(const std::string& str, const std::string& suffix) {
    if (str.size() < suffix.size()) return false;
    return toLowerAscii(str.substr(str.size() - suffix.size())) == toLowerAscii(suffix);
}

bool isDirectory(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return false;
    return S_ISDIR(st.st_mode);
}

std::string stripExtension(const std::string& filename) {
    size_t dot = filename.rfind('.');
    if (dot == std::string::npos || dot == 0) return filename;
    return filename.substr(0, dot);
}

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string findFirstNsoInDir(const std::string& dir_path) {
    DIR* dir = opendir(dir_path.c_str());
    if (!dir) return "";

    std::string found;
    while (struct dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        std::string full = joinPath(dir_path, name);
        if (fileExists(full) && (toLowerAscii(name) == "main" || endsWithInsensitive(name, ".nso"))) {
            found = full;
            break;
        }
    }
    closedir(dir);
    return found;
}

std::string probeMainInGameFolder(const std::string& folder_path) {
    if (!isDirectory(folder_path)) return "";

    const char* candidates[] = {
        "main",
        "main.nso",
        "exefs/main",
        "exefs/main.nso"
    };
    for (const char* rel : candidates) {
        std::string p = joinPath(folder_path, rel);
        if (fileExists(p)) return p;
    }

    std::string direct = findFirstNsoInDir(folder_path);
    if (!direct.empty()) return direct;

    std::string exefs = joinPath(folder_path, "exefs");
    if (isDirectory(exefs)) {
        return findFirstNsoInDir(exefs);
    }
    return "";
}

void scanSdRoot(const std::string& root_dir, std::vector<GameTarget>& out_targets) {
    DIR* dir = opendir(root_dir.c_str());
    if (!dir) return;

    while (struct dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;

        std::string full_path = joinPath(root_dir, name);

        if (isDirectory(full_path)) {
            GameTarget t;
            t.id = sanitizeFileName(name);
            t.display_name = name;
            t.title_name = name;
            t.title_id = parseTitleId(name);
            t.source_type = GameSourceType::SdDirectory;
            t.source_path = full_path;
            t.resolved_main_path = probeMainInGameFolder(full_path);
            t.has_main = !t.resolved_main_path.empty();
            out_targets.push_back(std::move(t));
        } else if (fileExists(full_path)) {
            std::string lower = toLowerAscii(name);
            if (lower == "main" || endsWithInsensitive(lower, ".nso")) {
                GameTarget t;
                std::string stem = (lower == "main") ? "main" : stripExtension(name);
                t.id = sanitizeFileName(stem);
                t.display_name = name;
                t.title_name = stem;
                t.title_id = parseTitleId(stem);
                t.source_type = GameSourceType::SdFile;
                t.source_path = full_path;
                t.resolved_main_path = full_path;
                t.has_main = true;
                out_targets.push_back(std::move(t));
            } else if (endsWithInsensitive(lower, ".nsp") || endsWithInsensitive(lower, ".xci")) {
                const bool is_nsp = endsWithInsensitive(lower, ".nsp");
                std::string stem = stripExtension(name);

                GameTarget t;
                t.id = sanitizeFileName(stem);
                t.display_name = name;
                t.title_name = stem;
                t.source_type = is_nsp ? GameSourceType::SdPackageNsp : GameSourceType::SdPackageXci;
                t.source_path = full_path;

                // Check if an extracted companion folder already exists beside the package
                std::string companion = joinPath(root_dir, stem);
                t.resolved_main_path = probeMainInGameFolder(companion);
                t.has_main = !t.resolved_main_path.empty();
                out_targets.push_back(std::move(t));
            }
        }
    }
    closedir(dir);
}

namespace {

// The name in the system's language, else any readable one. [21.0.0+] titles may keep their names
// Deflate-compressed (nacp_title.h); libnx's language choice then runs on a copy with the plain entries.
bool nameFrom(NsApplicationControlData* ctrl, std::string& out, std::string& diag, std::string* english) {
    std::vector<u8> entries;
    if (!nacp::titleEntries(reinterpret_cast<const u8*>(&ctrl->nacp), sizeof(ctrl->nacp), entries, diag)) return false;
    const size_t count = entries.size() / nacp::kEntrySize;
    // The English name too (entry 0 American, 1 British): PlayStation and Steam sites list games by it.
    for (size_t i = 0; english && i < 2 && i < count; ++i) {
        const char* name = reinterpret_cast<const char*>(&entries[i * nacp::kEntrySize]);
        if (nacp::validName(name, 0x200)) {
            *english = name;
            break;
        }
    }
    std::unique_ptr<NacpStruct> plain(new (std::nothrow) NacpStruct);
    if (plain) {
        std::memcpy(plain.get(), &ctrl->nacp, sizeof(NacpStruct));
        std::memset(plain->lang, 0, sizeof(plain->lang));
        std::memcpy(plain->lang, entries.data(), std::min(entries.size(), sizeof(plain->lang)));
        NacpLanguageEntry* lang = nullptr;
        if (R_SUCCEEDED(nacpGetLanguageEntry(plain.get(), &lang)) && lang &&
            nacp::validName(lang->name, sizeof(lang->name))) {
            out = lang->name;
            return true;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const char* name = reinterpret_cast<const char*>(&entries[i * nacp::kEntrySize]);
        if (nacp::validName(name, 0x200)) {
            out = name;
            return true;
        }
    }
    diag += ", no readable name in it";
    return false;
}

bool readTitleName(u64 tid, NsApplicationControlData* ctrl, std::string& out, std::string& diag, std::string* english) {
    u64 actual = 0;
    char buf[64];
    if (hosversionAtLeast(19, 0, 0)) {
        u32 unk = 0;
        std::memset(ctrl, 0, sizeof(*ctrl));
        const Result rc = nsGetApplicationControlData2(NsApplicationControlSource_Storage, tid, ctrl, sizeof(*ctrl),
                                                       0xFF, 0, &actual, &unk);
        std::string d;
        if (R_SUCCEEDED(rc) && nameFrom(ctrl, out, d, english)) return true;
        std::snprintf(buf, sizeof(buf), "call 2: 0x%X, %llu bytes", rc, static_cast<unsigned long long>(actual));
        diag = std::string(buf) + (R_SUCCEEDED(rc) ? ", " + d : "");
    }
    std::memset(ctrl, 0, sizeof(*ctrl));
    actual = 0;
    const Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, tid, ctrl, sizeof(*ctrl), &actual);
    std::string d;
    if (R_SUCCEEDED(rc) && nameFrom(ctrl, out, d, english)) return true;
    std::snprintf(buf, sizeof(buf), "call 1: 0x%X, %llu bytes", rc, static_cast<unsigned long long>(actual));
    diag += (diag.empty() ? "" : "; ") + std::string(buf) + (R_SUCCEEDED(rc) ? ", " + d : "");
    return false;
}

} // namespace

void scanInstalledTitles(std::vector<GameTarget>& out_targets, std::string& out_note) {
    Result rc = nsInitialize();
    if (R_FAILED(rc)) {
        out_note = "Installed title listing unavailable (ns service blocked/applet mode); showing SD targets.";
        return;
    }

    std::unique_ptr<NsApplicationControlData> ctrl(new (std::nothrow) NsApplicationControlData{});
    if (!ctrl) {
        nsExit();
        out_note = "Low memory for title metadata; showing SD targets.";
        return;
    }

    constexpr s32 kBatchSize = 64;
    std::vector<NsApplicationRecord> batch(kBatchSize);
    s32 offset = 0;
    size_t added = 0;

    while (true) {
        s32 out_count = 0;
        rc = nsListApplicationRecord(batch.data(), kBatchSize, offset, &out_count);
        if (R_FAILED(rc) || out_count <= 0) {
            break;
        }

        for (s32 i = 0; i < out_count; ++i) {
            const u64 tid = batch[i].application_id;
            if (tid == 0) continue;

            char tid_buf[24];
            std::snprintf(tid_buf, sizeof(tid_buf), "%016llX", static_cast<unsigned long long>(tid));
            std::string tid_str(tid_buf);

            std::string title_name = tid_str;
            std::string name_diag;
            std::string english_name;
            if (!readTitleName(tid, ctrl.get(), title_name, name_diag, &english_name)) {
                applog::write("title %s: no readable name in its control data (%s)", tid_str.c_str(), name_diag.c_str());
            }

            std::string safe_name = sanitizeFileName(title_name);

            // Check common SD locations where an extracted main NSO for this title might live
            std::string main_path;
            const std::string probe_dirs[] = {
                joinPath(kGamesDir, tid_str),
                joinPath(kGamesDir, safe_name),
                joinPath(kInputDir, tid_str),
                joinPath(kLegacyGamesDir, tid_str),
                joinPath(kLegacyGamesDir, safe_name),
                joinPath("sdmc:/atmosphere/contents", tid_str)
            };
            for (const auto& d : probe_dirs) {
                main_path = probeMainInGameFolder(d);
                if (!main_path.empty()) break;
            }

            GameTarget t;
            t.id = tid_str;
            t.display_name = title_name + " [" + tid_str + "]";
            t.source_type = GameSourceType::InstalledTitle;
            t.source_path = "title://" + tid_str;
            t.title_id = tid;
            t.title_name = title_name;
            if (english_name != title_name) t.english_name = english_name;
            if (!main_path.empty()) {
                t.resolved_main_path = main_path;     // a dumped main on the SD card wins
            } else {
                t.resolved_main_path = "exefs://" + tid_str + "/main";
                t.from_exefs = true;                  // read straight from the installed game
            }
            t.has_main = true;
            out_targets.push_back(std::move(t));
            ++added;
        }

        offset += out_count;
        if (out_count < kBatchSize) break;
    }

    nsExit();
    if (added > 0) {
        out_note = "Found " + std::to_string(added) + " installed title(s) + SD card targets.";
    } else {
        out_note = "No installed titles returned by ns; showing SD card targets.";
    }
}

} // namespace

bool fileExists(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return false;
    return S_ISREG(st.st_mode);
}

bool ensureDirectoryRecursive(const std::string& path) {
    if (path.empty()) return false;

    std::string clean = path;
    while (clean.size() > 1 && clean.back() == '/') {
        clean.pop_back();
    }

    if (isDirectory(clean)) return true;

    size_t start = 0;
    size_t scheme = clean.find(":/");
    if (scheme != std::string::npos) {
        start = scheme + 2;
    } else if (clean[0] == '/') {
        start = 1;
    }

    for (size_t i = start; i <= clean.size(); ++i) {
        if (i == clean.size() || clean[i] == '/') {
            std::string sub = clean.substr(0, i);
            if (!sub.empty() && sub.back() != ':') {
                if (mkdir(sub.c_str(), 0777) != 0 && errno != EEXIST) {
                    if (!isDirectory(sub)) return false;
                }
            }
        }
    }
    return isDirectory(clean);
}

bool ensureBaseDirectories() {
    bool ok = true;
    ok &= ensureDirectoryRecursive(kRootDir);
    ok &= ensureDirectoryRecursive(kGamesDir);
    ok &= ensureDirectoryRecursive(kInputDir);
    ok &= ensureDirectoryRecursive(kWorkDir);
    ok &= ensureDirectoryRecursive(kOutputDir);
    ok &= ensureDirectoryRecursive(kDraftsDir);
    return ok;
}

std::string sanitizeFileName(const std::string& raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 64));

    for (unsigned char ch : raw) {
        if (out.size() >= 64) break;
        if (ch < 0x20 || ch == '\\' || ch == '/' || ch == ':' || ch == '*' ||
            ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }

    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }

    if (out.empty() || out == "." || out == "..") {
        return "game";
    }
    return out;
}

std::vector<GameTarget> discoverGameTargets(std::string& out_status_note) {
    ensureBaseDirectories();

    std::vector<GameTarget> targets;
    scanSdRoot(kGamesDir, targets);
    scanSdRoot(kInputDir, targets);
    scanSdRoot(kLegacyGamesDir, targets);
    scanSdRoot(kLegacyInputDir, targets);
    scanInstalledTitles(targets, out_status_note);

    std::sort(targets.begin(), targets.end(), [](const GameTarget& a, const GameTarget& b) {
        if (a.has_main != b.has_main) return a.has_main > b.has_main;
        if (a.source_type != b.source_type) {
            return static_cast<int>(a.source_type) < static_cast<int>(b.source_type);
        }
        return toLowerAscii(a.display_name) < toLowerAscii(b.display_name);
    });

    return targets;
}

bool copyMainBinaryToWork(const GameTarget& target,
                          const std::string& dest_nso_path,
                          std::string& out_error,
                          const ProgressCallback& progress_cb) {
    if (target.from_exefs) {
        const size_t slash = dest_nso_path.rfind('/');
        if (slash != std::string::npos) ensureDirectoryRecursive(dest_nso_path.substr(0, slash));
        std::string why;
        if (exefs::copyInstalledMain(target.title_id, dest_nso_path, why, progress_cb)) return true;
        const AppletType at = appletGetAppletType();
        const bool applet = at != AppletType_Application && at != AppletType_SystemApplication;
        out_error = "Couldn't read main from the installed game: " + why +
                    (applet ? "\nTip: start TrophyScout as an application (hold R while opening a game)." : "") +
                    "\nDetails: sdmc:/switch/TrophyScout/log.txt. Or dump exefs/main and put it in "
                    "sdmc:/switch/TrophyScout/games/" + target.id + "/main";
        return false;
    }
    if (!target.has_main || target.resolved_main_path.empty()) {
        if (target.source_type == GameSourceType::SdPackageNsp ||
            target.source_type == GameSourceType::SdPackageXci) {
            out_error = "No extracted 'main' binary found for this NSP/XCI package. "
                        "Encrypted NSP/XCI containers are not decrypted directly; extract ExeFS 'main' "
                        "and place it in sdmc:/switch/TrophyScout/games/" + target.id + "/main";
        } else {
            out_error = "Selected folder does not contain an accessible 'main' or '*.nso' binary.";
        }
        return false;
    }

    struct stat st {};
    if (stat(target.resolved_main_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        out_error = "Source binary is missing or unreadable: " + target.resolved_main_path;
        return false;
    }

    const u64 total_size = static_cast<u64>(st.st_size);
    if (total_size == 0) {
        out_error = "Source binary is empty (0 bytes): " + target.resolved_main_path;
        return false;
    }

    const size_t slash = dest_nso_path.rfind('/');
    if (slash != std::string::npos) {
        if (!ensureDirectoryRecursive(dest_nso_path.substr(0, slash))) {
            out_error = "Failed to create working directory for: " + dest_nso_path;
            return false;
        }
    }

    FILE* in_fp = std::fopen(target.resolved_main_path.c_str(), "rb");
    if (!in_fp) {
        out_error = "Failed to open source binary for reading: " + target.resolved_main_path;
        return false;
    }

    FILE* out_fp = std::fopen(dest_nso_path.c_str(), "wb");
    if (!out_fp) {
        std::fclose(in_fp);
        out_error = "Failed to open work copy for writing: " + dest_nso_path;
        return false;
    }

    constexpr size_t kCopyBufSize = 128 * 1024;
    std::unique_ptr<u8[]> buf(new (std::nothrow) u8[kCopyBufSize]);
    if (!buf) {
        std::fclose(in_fp);
        std::fclose(out_fp);
        out_error = "Out of memory allocating copy buffer.";
        return false;
    }

    u64 copied = 0;
    if (progress_cb) progress_cb(0, total_size);

    while (true) {
        size_t n = std::fread(buf.get(), 1, kCopyBufSize, in_fp);
        if (n > 0) {
            if (std::fwrite(buf.get(), 1, n, out_fp) != n) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                out_error = "Write error while copying main binary to SD card work folder.";
                return false;
            }
            copied += n;
            if (progress_cb) progress_cb(copied, total_size);
        }
        if (n < kCopyBufSize) {
            if (std::ferror(in_fp)) {
                std::fclose(in_fp);
                std::fclose(out_fp);
                out_error = "Read error while copying source main binary.";
                return false;
            }
            break;
        }
    }

    std::fclose(in_fp);
    if (std::fclose(out_fp) != 0) {
        out_error = "Failed to flush work copy to SD card: " + dest_nso_path;
        return false;
    }

    if (copied != total_size) {
        out_error = "Incomplete copy (" + std::to_string(copied) + "/" + std::to_string(total_size) + " bytes).";
        return false;
    }

    return true;
}

u64 parseTitleId(const std::string& text) {
    if (text.size() != 16) return 0;
    u64 v = 0;
    for (char c : text) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<u64>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<u64>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<u64>(c - 'A' + 10);
        else return 0;
    }
    return v;
}

std::string titleIdHex(u64 tid) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(tid));
    return buf;
}

} // namespace selector
