#pragma once

#include "steam.h"

#include <cstddef>
#include <string>
#include <vector>

struct GameTarget;
struct NsoDecompressResult;
struct ScanResult;
struct Analysis;
namespace hook {
struct Result;
}

namespace ui {

constexpr int kConsoleCols = 80;
constexpr int kConsoleRows = 45;
constexpr size_t kListVisibleRows = 26;
constexpr size_t kResultVisibleRows = 34;

void init();
void exit();
bool isAppletMode();

std::string fitText(const std::string& text, size_t max_len);

void renderGameList(const std::vector<GameTarget>& targets,
                    size_t selected_idx,
                    size_t scroll_offset,
                    const std::string& status_banner,
                    size_t keyword_count,
                    bool applet_mode);

void renderStageProgress(const std::string& game_name,
                         int stage_num,
                         int total_stages,
                         const std::string& stage_title,
                         const std::string& detail,
                         double progress_01,
                         size_t keyword_count,
                         bool applet_mode);

struct ResultTab {
    std::string title;
    std::vector<std::string> lines;
};

struct OutputPaths {
    std::string keyword_txt;
    std::string keyword_json;
    std::string analysis_txt;
    std::string draft_json;
    std::string main_copy;     // the NSO as read, kept for Ghidra / PC tools
};

// Summary / Achievements / Functions / Saves & keys / Keywords, as console lines.
std::vector<ResultTab> buildResultTabs(const GameTarget& target,
                                       const NsoDecompressResult& nso_res,
                                       const ScanResult& scan_res,
                                       const Analysis& analysis,
                                       const OutputPaths& paths);

// The unlock hook (il2cpp games): what it hooks, the files, install state. r may be null (why says why).
ResultTab buildHookTab(const hook::Result* r, const std::string& why, const std::string& package_dir, bool installed,
                       const std::string& status);

void renderResults(const GameTarget& target,
                   const std::vector<ResultTab>& tabs,
                   size_t tab_idx,
                   size_t line_scroll,
                   size_t keyword_count,
                   bool applet_mode,
                   const std::string& extra_hint = std::string());

// Picking the game on Steam when its name gives several (or no) results: everything from the console.
void renderSteamPick(const std::string& game_name,
                     const std::string& term,
                     const std::vector<steam::App>& apps,
                     size_t selected,
                     const std::string& message,
                     size_t keyword_count,
                     bool applet_mode);

// A menu screen (the memory search): lines on top, a list with one selected (selected >= items.size(): none),
// a message near the bottom, the keys at the bottom.
void renderPanel(const std::string& subtitle,
                 const std::vector<std::string>& top,
                 const std::vector<std::string>& items,
                 size_t selected,
                 const std::string& message,
                 const std::string& keys,
                 size_t keyword_count,
                 bool applet_mode);

// The system keyboard, to type a name. False (why) when cancelled or not available (album / applet mode).
bool keyboard(const std::string& header, const std::string& initial, std::string& out, std::string& why);

void renderError(const std::string& game_name,
                 const std::string& stage,
                 const std::string& error_msg,
                 size_t keyword_count,
                 bool applet_mode);

} // namespace ui
