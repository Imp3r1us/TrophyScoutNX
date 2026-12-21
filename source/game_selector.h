#pragma once

#include "types.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum class GameSourceType {
    SdDirectory,
    SdFile,
    SdPackageNsp,
    SdPackageXci,
    InstalledTitle
};

struct GameTarget {
    std::string id;
    std::string display_name;
    GameSourceType source_type = GameSourceType::SdDirectory;
    std::string source_path;
    std::string resolved_main_path;
    u64 title_id = 0;          // 0 when unknown (SD folder not named after a title id)
    std::string title_name;    // game name without the "[TID]" suffix
    std::string english_name;  // the control data's English name, when it differs (other console languages)
    bool has_main = false;
    bool from_exefs = false;   // main is read from the installed game's ExeFS, not from a dumped file
};

namespace selector {

inline constexpr const char* kRootDir      = "sdmc:/switch/TrophyScout";
inline constexpr const char* kGamesDir     = "sdmc:/switch/TrophyScout/games";
inline constexpr const char* kInputDir     = "sdmc:/switch/TrophyScout/input";
inline constexpr const char* kWorkDir      = "sdmc:/switch/TrophyScout/work";
inline constexpr const char* kOutputDir    = "sdmc:/switch/TrophyScout/output";
inline constexpr const char* kDraftsDir    = "sdmc:/switch/TrophyScout/drafts";
inline constexpr const char* kHooksDir     = "sdmc:/switch/TrophyScout/hooks";
inline constexpr const char* kListsDir     = "sdmc:/switch/TrophyScout/lists";   // <TID>.txt: PC / PS4 list
inline constexpr const char* kEventsDir    = "sdmc:/switch/TrophyScout/events";  // <TID>.txt: GameMaker event hooks
inline constexpr const char* kKeywordsPath = "sdmc:/switch/TrophyScout/keywords.txt";
inline constexpr const char* kLogPath      = "sdmc:/switch/TrophyScout/log.txt";
// Folders of the earlier "string_scanner" builds, still searched for dumped binaries.
inline constexpr const char* kLegacyGamesDir = "sdmc:/switch/string_scanner/games";
inline constexpr const char* kLegacyInputDir = "sdmc:/switch/string_scanner/input";

using ProgressCallback = std::function<void(u64 done, u64 total)>;

bool ensureDirectoryRecursive(const std::string& path);
bool ensureBaseDirectories();
std::string sanitizeFileName(const std::string& raw);
// 16 hex digits -> title id, else 0.
u64 parseTitleId(const std::string& text);
std::string titleIdHex(u64 tid);
bool fileExists(const std::string& path);

std::vector<GameTarget> discoverGameTargets(std::string& out_status_note);

bool copyMainBinaryToWork(const GameTarget& target,
                          const std::string& dest_nso_path,
                          std::string& out_error,
                          const ProgressCallback& progress_cb = nullptr);

} // namespace selector
