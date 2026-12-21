#include "analyzer.h"
#include "applog.h"
#include "nca.h"
#include "engines.h"
#include "exefs.h"
#include "game_selector.h"
#include "hook.h"
#include "livecheck.h"
#include "memscreen.h"
#include "reflist.h"
#include "steam.h"
#include "level5.h"
#include "truetrophies.h"
#include "update.h"
#include "nso.h"
#include "scanner.h"
#include "ui.h"

#include <chrono>
#include <switch.h>
#include <malloc.h>
#include <algorithm>
#include <functional>
#include <memory>
#include <cstdio>
#include <string>
#include <vector>

namespace {

enum class ScreenState {
    GameList,
    ScanResults,
    ErrorView,
    SteamPick,    // choosing the game's Steam entry (R on the game list)
    MemSearch     // the running game's memory search (L on the game list)
};

void adjustListScroll(size_t selected, size_t total, size_t& scroll_offset) {
    if (total == 0) {
        scroll_offset = 0;
        return;
    }
    if (selected < scroll_offset) {
        scroll_offset = selected;
    } else if (selected >= scroll_offset + ui::kListVisibleRows) {
        scroll_offset = selected - ui::kListVisibleRows + 1;
    }
}

} // namespace

extern "C" char* fake_heap_start;
extern "C" char* fake_heap_end;

namespace {

// Heap still free: the part malloc hasn't taken from the system yet, plus its free blocks.
u64 freeHeap() {
    const struct mallinfo mi = mallinfo();
    const u64 total = static_cast<u64>(fake_heap_end - fake_heap_start);
    const u64 taken = static_cast<u64>(mi.arena);
    return (total > taken ? total - taken : 0) + static_cast<u64>(mi.fordblks);
}

// No unlock found: a recording hook instead, for any engine with names (Unity methods, Unreal functions, C#
// port methods, native symbols). It unlocks nothing; it shows which functions run when the player earns
// something, for an events file (switch/TrophyScout/events/<TID>.txt: id | function).
// A numbered hook's names from the reference list, when its ids didn't name most of them: Steam's ACHIEVEMENT_00..
// in the enum's order, or a Sony trophy id (TROPHY_n) by the list's number n or by its position in a PSN list.
void nameByNumber(hook::Result& r, const Analysis& a) {
    if (r.by_name || a.reference.empty() || r.achievements.empty()) return;
    std::vector<long long> values;
    size_t named = 0;
    for (const auto& ach : r.achievements) {
        values.push_back(ach.value);
        named += !ach.display.empty();
    }
    if (named * 2 >= values.size()) return;
    const bool sony = r.enum_name.find("Sony") != std::string::npos;
    std::string how;
    const std::vector<int> num = reflist::forValues(a.reference, values, sony, how);
    size_t got = 0;
    for (size_t k = 0; k < num.size(); ++k) {
        if (num[k] < 0) continue;
        const RefAchievement& x = a.reference[static_cast<size_t>(num[k])];
        r.achievements[k].display = x.name;
        r.achievements[k].desc = x.desc;
        r.achievements[k].hidden = x.hidden;
        ++got;
    }
    r.log.push_back(got ? "names from the reference list by " + how + ": " + std::to_string(got) + " of " +
                              std::to_string(values.size())
                        : std::string("reference list: its ids aren't numbered like the hook's ") +
                              (sony ? "Sony trophy ids (nor a PSN list of the same count)" : "values"));
}

// A PlayStation port's trophy names from TrueTrophies, for a hook that no list names: a Sony trophy hook (by
// number), or a hook by the game's own keys when the game also orders them (a GameMaker trophy_init table: the
// order is the PSN one). The list is written as lists/<tid>.txt and used at once (the next analysis reads it too).
bool psnListWanted(const hook::Result& r, const Analysis& a) {
    if (!r.ok || r.achievements.empty()) return false;
    size_t named = 0;
    for (const auto& ach : r.achievements) named += !ach.display.empty();
    if (named * 2 >= r.achievements.size()) return false;
    if (!r.by_name) return r.enum_name.find("Sony") != std::string::npos;
    const auto& order = a.gm_script.order;
    if (order.empty()) return false;
    size_t in_order = 0;   // most names in the game's order: a few others (a PC list's keys) don't stop it
    for (const auto& ach : r.achievements) {
        in_order += std::find(order.begin(), order.end(), ach.name) != order.end();
    }
    return in_order * 2 > r.achievements.size();
}

void psnListFor(hook::Result& r, Analysis& a, const std::string& title, const std::string& tid,
                const std::string& english = std::string()) {
    if (!psnListWanted(r, a)) return;
    truetrophies::Keys keys;
    if (r.by_name) {
        keys.order = a.gm_script.order;
        keys.numbers = a.gm_script.numbers;
        keys.from = a.gm_script.order_from;
    }
    std::string path, summary, why;
    // Numbered: the highest trophy number + 1 (a Level-5 hook checks 1..33, the page has the Platinum 0 too).
    size_t slots = r.achievements.size();
    if (!r.by_name) {
        for (const auto& ach : r.achievements) slots = std::max(slots, static_cast<size_t>(ach.value) + 1);
        if (r.enum_name.find("script command") != std::string::npos) slots = 0;   // range unknown: any list size
    }
    bool got_list = truetrophies::fetchList(title, tid, slots, r.by_name ? &keys : nullptr, path, summary, why);
    if (!got_list && !english.empty() && english != title) {   // the console's language: TrueTrophies names it in English
        std::string why2;
        got_list = truetrophies::fetchList(english, tid, slots, r.by_name ? &keys : nullptr, path, summary, why2);
        why += "; " + why2;
    }
    if (!got_list) {
        r.log.push_back("PlayStation list: " + why);
        applog::write("truetrophies: %s", why.c_str());
        return;
    }
    applog::write("truetrophies: %s -> %s", summary.c_str(), path.c_str());
    reflist::List list;
    if (!reflist::load(path, list, why)) {
        r.log.push_back("PlayStation list: " + summary + ", but it can't be read back: " + why);
        return;
    }
    reflist::apply(list, a, nullptr);
    r.log.push_back("PlayStation list: " + summary +
                    (r.by_name ? " (keys in " + (keys.from.empty() ? std::string("the game's") : keys.from) + "'s order)"
                               : std::string(" (the hook is a Sony trophy hook)")));
    if (!r.by_name) {
        nameByNumber(r, a);
        return;
    }
    size_t got = 0;
    for (auto& ach : r.achievements) {
        for (const auto& x : a.reference) {
            if (x.id != ach.name || !ach.display.empty()) continue;
            ach.display = x.name;
            ach.desc = x.desc;
            ach.hidden = x.hidden;
            ++got;
        }
    }
    r.log.push_back("names from the PlayStation list by key: " + std::to_string(got) + " of " +
                    std::to_string(r.achievements.size()));
}

void recordingInstead(hook::Result& r, const std::string& main_nso, const std::vector<u8>& metadata) {
    if (r.ok) return;
    hook::Result rec = hook::makeRecord(main_nso, metadata);
    if (!rec.ok) {
        r.log.push_back("no recording hook either: " + rec.why);
        return;
    }
    std::vector<std::string> log = r.log;
    log.push_back("no unlock found (" + r.why + "): a recording hook instead, to find the events");
    log.insert(log.end(), rec.log.begin(), rec.log.end());
    rec.log = log;
    r = rec;
}

// Whether the hook step fits: main's image (to the end of .data), its largest compressed segment while it's
// decompressed, the metadata, and as much again for its parsed tables, plus 32 MB for the rest. Logged either
// way. A failed allocation aborts the homebrew (and with it hbloader), so this is checked first.
bool hookFits(const std::string& work_nso, FILE* mf, bool applet_mode) {
    NsoHeader h {};
    u64 image = 0, seg = 0, md = 0;
    if (FILE* nf = std::fopen(work_nso.c_str(), "rb")) {
        if (std::fread(&h, sizeof(h), 1, nf) == 1) {
            image = static_cast<u64>(h.data.memory_offset) + h.data.decompressed_size;
            seg = std::max<u64>(h.text_file_size, std::max<u64>(h.rodata_file_size, h.data_file_size));
        }
        std::fclose(nf);
    }
    if (mf && std::fseek(mf, 0, SEEK_END) == 0) {
        md = static_cast<u64>(std::ftell(mf));
        std::fseek(mf, 0, SEEK_SET);
    }
    const u64 need = image + seg + 2 * md + (32ull << 20);
    const u64 free_now = freeHeap();
    applog::write("hook: needs about %llu MB (main %llu, segment %llu, metadata %llu x2, 32 spare), %llu MB free (%s)",
                  static_cast<unsigned long long>(need >> 20), static_cast<unsigned long long>(image >> 20),
                  static_cast<unsigned long long>(seg >> 20), static_cast<unsigned long long>(md >> 20),
                  static_cast<unsigned long long>(free_now >> 20), applet_mode ? "applet" : "application");
    return image != 0 && need <= free_now;
}

} // namespace

int main(int argc, char* argv[]) {
    // The file the updater replaces: this .nro, wherever and however it's named.
    const std::string self_nro = update::selfPath(argc, argv);

    ui::init();
    const bool applet_mode = ui::isAppletMode();

    PadState pad {};
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    selector::ensureBaseDirectories();
    applog::setPath(selector::kLogPath);
    applog::write("---- TrophyScout %s started, applet type %d (%s)", APP_VERSION_STR,
                  static_cast<int>(appletGetAppletType()), applet_mode ? "applet mode" : "application");
    std::vector<std::string> keywords = scanner::loadKeywords(selector::kKeywordsPath, true);

    std::vector<GameTarget> targets;

    ScreenState state = ScreenState::GameList;
    size_t selected_idx = 0;
    size_t list_scroll = 0;

    GameTarget active_target;
    NsoDecompressResult last_nso_res;
    ScanResult last_scan_res;
    Analysis last_analysis;
    ui::OutputPaths last_paths;
    std::vector<ui::ResultTab> result_tabs;
    size_t result_tab = 0;
    hook::Result last_hook;
    bool hook_tried = false;
    std::string hook_why, hook_package, hook_status, hook_tid, hook_game;
    size_t hook_tab = 0;          // index of the Hook tab in result_tabs, 0 = none
    bool hook_confirm = false;    // Y pressed once on the Hook tab
    auto refreshHookTab = [&]() {
        if (hook_tab == 0 || hook_tab >= result_tabs.size()) return;
        const bool inst = last_hook.ok && hook::installed(last_hook, "sdmc:", hook_tid);
        result_tabs[hook_tab] = ui::buildHookTab(hook_tried ? &last_hook : nullptr, hook_why, hook_package, inst, hook_status);
    };
    // Steam list (R on the game list): the search's results, the one selected, for which game.
    std::vector<steam::App> steam_apps;
    size_t steam_sel = 0;
    std::string steam_tid, steam_game, steam_term, steam_msg;
    std::string status_banner;
    auto steamFetch = [&](const steam::App& app) {
        std::string path, summary, why;
        if (steam::fetchApp(app, steam_tid, path, summary, why)) {
            status_banner = "Steam list: " + summary + ". Press A to analyze with it.";
            applog::write("steam: %s -> %s", summary.c_str(), path.c_str());
            return true;
        }
        status_banner = "Steam list: " + why;
        applog::write("steam: %s: %s", steam_game.c_str(), why.c_str());
        return false;
    };
    // Updater (ZL on the game list): the first press checks, a second one installs what it found.
    update::Check update_check;
    bool update_ready = false;
    std::string last_error_stage;
    std::string last_error_msg;
    size_t line_scroll = 0;

    targets = selector::discoverGameTargets(status_banner);

    bool dirty = true;
    u64 hold_ticks = 0;

    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 kDown = padGetButtonsDown(&pad);
        const u64 kHeld = padGetButtons(&pad);

        if (kDown & HidNpadButton_Plus) {
            break;
        }

        // Key auto-repeat for smooth scrolling when D-Pad Up/Down is held
        bool repeat_up = false;
        bool repeat_down = false;
        const bool up_held = (kHeld & (HidNpadButton_Up | HidNpadButton_StickLUp)) != 0;
        const bool down_held = (kHeld & (HidNpadButton_Down | HidNpadButton_StickLDown)) != 0;
        if (up_held || down_held) {
            ++hold_ticks;
            if (hold_ticks > 20 && (hold_ticks % 4) == 0) {
                repeat_up = up_held;
                repeat_down = down_held;
            }
        } else {
            hold_ticks = 0;
        }

        const bool press_up = ((kDown & (HidNpadButton_Up | HidNpadButton_StickLUp)) != 0) || repeat_up;
        const bool press_down = ((kDown & (HidNpadButton_Down | HidNpadButton_StickLDown)) != 0) || repeat_down;

        if ((kDown & HidNpadButton_X) && state != ScreenState::SteamPick && state != ScreenState::MemSearch) {
            keywords = scanner::loadKeywords(selector::kKeywordsPath, true);
            status_banner = "Reloaded " + std::to_string(keywords.size()) + " keyword(s) from keywords.txt";
            dirty = true;
        }

        if (state == ScreenState::GameList) {
            if (kDown & HidNpadButton_ZL) {
                if (update_ready) {
                    ui::renderGameList(targets, selected_idx, list_scroll,
                                       "Downloading TrophyScout " + update_check.release.version + "...", keywords.size(),
                                       applet_mode);
                    std::string summary;
                    update::install(update_check, summary);
                    status_banner = summary;
                    update_ready = false;
                } else {
                    ui::renderGameList(targets, selected_idx, list_scroll, "Checking GitHub for a new TrophyScout...",
                                       keywords.size(), applet_mode);
                    update_check = update::check(self_nro);
                    status_banner = update_check.message;
                    update_ready = update_check.state == update::State::Available ||
                                   update_check.state == update::State::Different;
                    if (update_ready && !update_check.release.notes.empty()) {
                        status_banner += " Changes:";
                        for (const auto& n : update_check.release.notes) status_banner += " - " + n;
                    }
                }
                dirty = true;
                continue;
            }
            if (kDown && update_ready) update_ready = false;   // any other button: no install
            if (kDown & HidNpadButton_L) {
                // Memory search in the running game (dmnt:cht), ending in TrophyNX memory rules.
                std::string why;
                if (memscreen::open(targets, why)) {
                    state = ScreenState::MemSearch;
                } else {
                    status_banner = why;
                }
                dirty = true;
                continue;
            }
            if (kDown & HidNpadButton_Minus) {
                // The running game's hook: patch applied, calls, recorded achievements (dmnt:cht).
                std::string title;
                ui::ResultTab tab = livecheck::run(title);
                for (const auto& l : tab.lines) applog::write("check: %s", l.c_str());
                active_target = GameTarget();
                active_target.id = title;
                active_target.display_name = "Running game " + title;
                result_tabs.assign(1, tab);
                hook_tab = 0;
                result_tab = 0;
                line_scroll = 0;
                state = ScreenState::ScanResults;
                dirty = true;
                continue;
            }
            if ((kDown & HidNpadButton_R) && !targets.empty()) {
                // The selected game's Steam list, fetched here (as tools/fetch_steam.py does on a PC): the next
                // analysis matches it and searches the game's strings for every entry. One exact title is taken
                // at once; otherwise a menu lists Steam's results (and X types another name).
                const GameTarget& t = targets[selected_idx];
                if (!t.title_id) {
                    status_banner = "Steam list: only for installed games (a title id names the list)";
                } else {
                    steam_tid = selector::titleIdHex(t.title_id);
                    steam_game = t.title_name.empty() ? t.display_name : t.title_name;
                    steam_term = steam::searchTerm(steam_game);
                    ui::renderGameList(targets, selected_idx, list_scroll, "Asking Steam about \"" + steam_term + "\"...",
                                       keywords.size(), applet_mode);
                    std::string why;
                    if (!steam::searchApps(steam_term, steam_apps, why)) {
                        status_banner = "Steam list: " + why;
                        applog::write("steam: search \"%s\": %s", steam_term.c_str(), why.c_str());
                    } else {
                        const int one = steam::pick(steam_term, steam_apps, why);
                        if (one >= 0 && steamFetch(steam_apps[static_cast<size_t>(one)])) {
                            // done: status_banner says so
                        } else {
                            steam_sel = one >= 0 ? static_cast<size_t>(one) : 0;
                            steam_msg = one >= 0 ? status_banner
                                        : steam_apps.empty() ? "No Steam game is called \"" + steam_term + "\"."
                                                             : "Several Steam games match \"" + steam_term + "\": pick the right one.";
                            state = ScreenState::SteamPick;
                        }
                    }
                }
                dirty = true;
                continue;
            }
            if (kDown & HidNpadButton_Y) {
                targets = selector::discoverGameTargets(status_banner);
                selected_idx = 0;
                list_scroll = 0;
                dirty = true;
            }

            if (!targets.empty()) {
                if (press_up) {
                    if (selected_idx == 0) {
                        selected_idx = targets.size() - 1;
                    } else {
                        --selected_idx;
                    }
                    adjustListScroll(selected_idx, targets.size(), list_scroll);
                    dirty = true;
                } else if (press_down) {
                    selected_idx = (selected_idx + 1) % targets.size();
                    adjustListScroll(selected_idx, targets.size(), list_scroll);
                    dirty = true;
                }
            }

            if ((kDown & HidNpadButton_A) && !targets.empty()) {
                active_target = targets[selected_idx];
                const std::string safe_id = selector::sanitizeFileName(active_target.id);
                const std::string work_dir = std::string(selector::kWorkDir) + "/" + safe_id;
                const std::string work_nso = work_dir + "/main_copy.nso";
                const std::string work_bin = work_dir + "/main_decompressed.bin";
                const std::string draft_id = active_target.title_id ? selector::titleIdHex(active_target.title_id) : safe_id;
                last_paths.keyword_txt = std::string(selector::kOutputDir) + "/" + safe_id + "_results.txt";
                last_paths.keyword_json = std::string(selector::kOutputDir) + "/" + safe_id + "_results.json";
                last_paths.analysis_txt = std::string(selector::kOutputDir) + "/" + safe_id + "_analysis.txt";
                last_paths.draft_json = std::string(selector::kDraftsDir) + "/" + draft_id + ".json";
                last_paths.main_copy = work_nso;
                const char* copy_title = active_target.from_exefs ? "Reading main from the installed game"
                                                                  : "Copying main binary to working folder";

                selector::ensureDirectoryRecursive(work_dir);
                applog::write("analyze: %s (%s) from %s", active_target.display_name.c_str(),
                              active_target.id.c_str(), active_target.resolved_main_path.c_str());

                // Stage 1: Copy/unpack main binary to working directory
                std::string copy_err;
                u64 last_ui_bytes = 0;
                ui::renderStageProgress(active_target.display_name, 1, 7,
                                        copy_title,
                                        work_nso, 0.0, keywords.size(), applet_mode);

                bool ok = selector::copyMainBinaryToWork(
                    active_target, work_nso, copy_err,
                    [&](u64 done, u64 total) {
                        if (done == total || done - last_ui_bytes >= 512 * 1024) {
                            last_ui_bytes = done;
                            double p = (total > 0) ? static_cast<double>(done) / static_cast<double>(total) : 1.0;
                            ui::renderStageProgress(active_target.display_name, 1, 7,
                                                    copy_title,
                                                    std::to_string(done / 1024) + " / " + std::to_string(total / 1024) + " KB",
                                                    p, keywords.size(), applet_mode);
                        }
                    });

                if (!ok) {
                    last_error_stage = "Step 1: Unpack / Copy main Binary";
                    last_error_msg = copy_err;
                    applog::write("error: %s: %s", last_error_stage.c_str(), last_error_msg.c_str());
                    state = ScreenState::ErrorView;
                    dirty = true;
                    continue;
                }

                // Stage 2 & 3: NSO0 Header Validation & LZ4 Segment Decompression
                ui::renderStageProgress(active_target.display_name, 2, 7,
                                        "Validating NSO0 header & bounds",
                                        work_nso, 0.25, keywords.size(), applet_mode);

                last_nso_res = nso::parseAndDecompressNso(
                    work_nso, work_bin,
                    [&](size_t seg_idx, size_t seg_count, const std::string& seg_name, double seg_p) {
                        double overall = (static_cast<double>(seg_idx) + seg_p) /
                                         static_cast<double>(std::max<size_t>(1, seg_count));
                        ui::renderStageProgress(active_target.display_name, 3, 7,
                                                "Decompressing LZ4 segments -> main_decompressed.bin",
                                                "Segment " + seg_name + " (" + std::to_string(seg_idx + 1) +
                                                "/" + std::to_string(seg_count) + ")",
                                                overall, keywords.size(), applet_mode);
                    });

                if (!last_nso_res.success) {
                    last_error_stage = "Step 2/3: NSO0 Parsing & LZ4 Decompression";
                    last_error_msg = last_nso_res.error;
                    applog::write("error: %s: %s", last_error_stage.c_str(), last_error_msg.c_str());
                    state = ScreenState::ErrorView;
                    dirty = true;
                    continue;
                }

                // Stage 4: Chunked Keyword Scanning (128 KB + overlap)
                u64 last_scan_ui = 0;
                ui::renderStageProgress(active_target.display_name, 4, 7,
                                        "Scanning decompressed binary (128 KB chunked + overlap)",
                                        "Searching ASCII & UTF-16LE keywords...",
                                        0.0, keywords.size(), applet_mode);

                last_scan_res = scanner::scanBinaryChunked(
                    work_bin, last_nso_res, keywords,
                    [&](u64 done, u64 total, size_t matches_found) {
                        if (done == total || done - last_scan_ui >= 512 * 1024) {
                            last_scan_ui = done;
                            double p = (total > 0) ? static_cast<double>(done) / static_cast<double>(total) : 1.0;
                            ui::renderStageProgress(active_target.display_name, 4, 7,
                                                    "Scanning decompressed binary (128 KB chunked + overlap)",
                                                    std::to_string(done / 1024) + " / " + std::to_string(total / 1024) +
                                                    " KB | Matches: " + std::to_string(matches_found),
                                                    p, keywords.size(), applet_mode);
                        }
                    });

                if (!last_scan_res.success) {
                    last_error_stage = "Step 4: Chunked Keyword Scanning";
                    last_error_msg = last_scan_res.error;
                    applog::write("error: %s: %s", last_error_stage.c_str(), last_error_msg.c_str());
                    state = ScreenState::ErrorView;
                    dirty = true;
                    continue;
                }

                // PC / PS4 list of the same game (tools/fetch_steam.py, the Y fetch, or pasted), read before the
                // analysis: every string read from main and the game's files is searched for its entries.
                const std::string list_path = std::string(selector::kListsDir) + "/" + draft_id + ".txt";
                reflist::List ref;
                std::string ref_why;
                const bool have_ref = reflist::load(list_path, ref, ref_why);
                std::unique_ptr<reflist::Finder> ref_finder;
                if (have_ref) ref_finder.reset(new reflist::Finder(ref));
                std::function<void(const std::string&, const std::string&, u64)> observer;
                if (ref_finder) {
                    reflist::Finder* fp = ref_finder.get();
                    observer = [fp](const std::string& s, const std::string& where, u64 off) { fp->onString(s, where, off); };
                }

                // Stage 5: Analysis for TrophyNX (engine, achievement ids, save hints, keys, symbols)
                last_analysis = analyzer::analyze(
                    work_bin, last_nso_res,
                    [&](double p, const std::string& what) {
                        ui::renderStageProgress(active_target.display_name, 5, 7,
                                                "Analyzing for TrophyNX", what, p,
                                                keywords.size(), applet_mode);
                    }, observer);
                if (!last_analysis.success) {
                    last_error_stage = "Step 5: Analysis";
                    last_error_msg = last_analysis.error;
                    applog::write("error: %s: %s", last_error_stage.c_str(), last_error_msg.c_str());
                    state = ScreenState::ErrorView;
                    dirty = true;
                    continue;
                }

                // Stage 6: The game's own files (romfs), where most engines keep the game's names.
                if (active_target.title_id != 0) {
                    ui::renderStageProgress(active_target.display_name, 6, 7, "Opening the game's files",
                                            "mounting, or decrypting the base game with prod.keys", 0.0,
                                            keywords.size(), applet_mode);
                    GameFiles files;
                    std::string files_why;
                    nca::resetCompressedStats();
                    const auto scan_start = std::chrono::steady_clock::now();
                    if (exefs::openGameFiles(active_target.title_id, files, files_why)) {
                        engines::scanGameFiles(files, last_analysis, [&](double p, const std::string& what) {
                            ui::renderStageProgress(active_target.display_name, 6, 7,
                                                    "Searching the game's files (" + files.how + ")", what, p,
                                                    keywords.size(), applet_mode);
                        }, work_dir);
                        const double secs =
                            std::chrono::duration<double>(std::chrono::steady_clock::now() - scan_start).count();
                        const nca::CompressedStats cs = nca::compressedStats();
                        if (cs.blocks) {
                            applog::write("romfs: searched in %.0f s; compressed blocks: %llu decompressed (%llu MB read in "
                                          "%.1f s, %llu MB out in %.1f s), %llu reads from them",
                                          secs, static_cast<unsigned long long>(cs.blocks),
                                          static_cast<unsigned long long>(cs.read_bytes >> 20), cs.read_seconds,
                                          static_cast<unsigned long long>(cs.out_bytes >> 20), cs.lz4_seconds,
                                          static_cast<unsigned long long>(cs.calls));
                        } else {
                            applog::write("romfs: searched in %.0f s", secs);
                        }
                    } else {
                        last_analysis.game_files_notes.push_back("Couldn't open the game's files: " + files_why);
                    }
                } else {
                    last_analysis.game_files_notes.push_back("Not an installed game: only main was read.");
                }
                analyzer::guessReader(last_analysis);

                // Unreal Engine: the achievement enums and their values, from the reflection data in main.
                if (!applet_mode && std::find(last_analysis.engines.begin(), last_analysis.engines.end(), "Unreal Engine") !=
                                         last_analysis.engines.end()) {
                    std::string uwhy;
                    std::vector<engines::Il2cppEnum> ue;
                    for (const auto& e : hook::unrealAchievementEnums(work_nso, uwhy)) {
                        engines::Il2cppEnum x;
                        x.name = e.name;
                        for (const auto& m : e.members) x.members.push_back(EnumMember{m.name, m.value});
                        ue.push_back(std::move(x));
                    }
                    const size_t kept = engines::addAchievementEnums(ue, "main (Unreal reflection data)", last_analysis);
                    applog::write("unreal: %zu achievement enum(s)%s%s", kept, uwhy.empty() ? "" : ", ", uwhy.c_str());
                    if (kept) {
                        last_analysis.notes.push_back("Unreal Engine: " + std::to_string(kept) +
                                                      " achievement enum(s) with their values, from main's reflection data.");
                    }
                }

                // PC / PS4 list of the same game (tools/fetch_steam.py, or pasted): names the drafts.
                last_analysis.string_observer = nullptr;
                {
                    if (have_ref) {
                        const size_t n = reflist::apply(ref, last_analysis, ref_finder.get());
                        size_t by_text = 0;
                        for (const auto& r : last_analysis.reference) by_text += r.how == "text";
                        applog::write("reference list %s: %zu of %zu matched (%zu by the key beside their names); "
                                      "reverse search: %zu of %zu seen in %zu strings",
                                      ref.source.c_str(), n, ref.entries.size(), by_text, ref_finder->entriesSeen(),
                                      ref.entries.size(), ref_finder->strings());
                        last_analysis.notes.push_back("Reference list " + ref.source + ": " + std::to_string(n) + " of " +
                                                      std::to_string(ref.entries.size()) + " matched (Achievements tab), " +
                                                      std::to_string(ref_finder->entriesSeen()) +
                                                      " seen somewhere in the game's strings (List tab).");
                    } else if (ref_why.rfind("no list at", 0) != 0) {
                        applog::write("reference list %s: %s", list_path.c_str(), ref_why.c_str());
                    } else {
                        last_analysis.notes.push_back("No PC / PS4 list: put one in " + list_path +
                                                      " (tools/fetch_steam.py) to name the achievements.");
                    }
                }

                // Unlock hook (exefs patch + TrophyNX memory list): Unity il2cpp from main + global-metadata.dat,
                // Unreal Engine from the reflection data in main.
                last_hook = hook::Result();
                hook_tried = false;
                hook_status.clear();
                hook_why.clear();
                hook_package.clear();
                hook_confirm = false;
                hook_tid = draft_id;
                {
                    // Unity: the metadata taken from the running game's memory (the - check) matches the update's
                    // main; the RomFS copy can be the base game's.
                    // Only for this exact build: the marker the - check wrote must name main's build id in full.
                    FILE* mf = nullptr;
                    std::string md_cache_note;   // a memory copy from another build, left out
                    if (active_target.title_id) {
                        std::string main_build, marker;
                        NsoHeader nh {};
                        if (FILE* nf = std::fopen(work_nso.c_str(), "rb")) {
                            if (std::fread(&nh, sizeof(nh), 1, nf) == 1) {
                                char b[3];
                                for (u8 x : nh.module_id) {
                                    std::snprintf(b, sizeof(b), "%02X", x);
                                    main_build += b;
                                }
                            }
                            std::fclose(nf);
                        }
                        if (FILE* bf = std::fopen((work_dir + "/global-metadata.mem.build").c_str(), "rb")) {
                            char b[160] = {};
                            marker.assign(b, std::fread(b, 1, sizeof(b) - 1, bf));
                            std::fclose(bf);
                        }
                        const std::string mem = work_dir + "/global-metadata.mem.dat";
                        const bool same = !main_build.empty() && marker == main_build;   // " none" or another build: no
                        if (same) mf = std::fopen(mem.c_str(), "rb");
                        if (mf) {
                            applog::write("hook: using global-metadata.dat taken from the game's memory (build %s)",
                                          main_build.substr(0, 16).c_str());
                        } else if (FILE* old = std::fopen(mem.c_str(), "rb")) {
                            std::fclose(old);
                            applog::write("hook: global-metadata.mem.dat is from another build (marker %s, main %s): not used",
                                          marker.empty() ? "none" : marker.substr(0, 16).c_str(), main_build.substr(0, 16).c_str());
                            md_cache_note = "memory copy is from " +
                                            (marker.empty() ? std::string("an unknown build (no marker)")
                                                            : "build " + marker.substr(0, 16)) +
                                            ", main is " + main_build.substr(0, 16) +
                                            ": not used (press - in the running game again)";
                        }
                    }
                    if (!mf && active_target.title_id) mf = std::fopen((work_dir + "/global-metadata.dat").c_str(), "rb");
                    const bool unreal = std::find(last_analysis.engines.begin(), last_analysis.engines.end(),
                                                  "Unreal Engine") != last_analysis.engines.end();
                    // GameMaker: hooks on the game's own events, from an events file (id | gml function).
                    std::string events_text;
                    if (FILE* ef = std::fopen((std::string(selector::kEventsDir) + "/" + draft_id + ".txt").c_str(), "rb")) {
                        char eb[4096];
                        for (size_t n; (n = std::fread(eb, 1, sizeof(eb), ef)) > 0;) events_text.append(eb, n);
                        std::fclose(ef);
                    }
                    std::vector<hook::EventSpec> events;
                    std::string events_why;
                    const bool gamemaker = std::find(last_analysis.engines.begin(), last_analysis.engines.end(),
                                                     "GameMaker") != last_analysis.engines.end();
                    // GameMaker without an events file, or one that starts with "record": the recording hook.
                    bool record = gamemaker && events_text.empty();
                    {
                        size_t b = 0;
                        while (b < events_text.size()) {
                            size_t e = events_text.find('\n', b);
                            if (e == std::string::npos) e = events_text.size();
                            std::string line = events_text.substr(b, e - b);
                            b = e + 1;
                            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                            if (line.empty() || line[0] == '#') continue;
                            record = record || line == "record";
                            break;
                        }
                    }
                    if (!record && !events_text.empty() && !hook::parseEvents(events_text, events, events_why)) {
                        applog::write("hook: events file: %s", events_why.c_str());
                    }
                    if (!active_target.title_id) {
                        if (mf) std::fclose(mf);
                        hook_why = "not an installed game";
                    } else if (record || !events.empty() || (!mf && !unreal)) {   // only main: fine in applet mode too
                        const bool native = !record && events.empty();   // not Unity, Unreal or GameMaker
                        // Unity events name methods (Class.Method), and Unity recording picks methods: the
                        // metadata, read at its exact size.
                        std::vector<u8> event_metadata;
                        if (mf && (!events.empty() || (record && !gamemaker)) && std::fseek(mf, 0, SEEK_END) == 0) {
                            const long size = std::ftell(mf);
                            if (size > 0 && static_cast<unsigned long long>(size) < freeHeap() / 2) {
                                event_metadata.resize(static_cast<size_t>(size));
                                std::fseek(mf, 0, SEEK_SET);
                                if (std::fread(event_metadata.data(), 1, event_metadata.size(), mf) != event_metadata.size()) {
                                    event_metadata.clear();
                                }
                            }
                        }
                        if (mf) std::fclose(mf);
                        ui::renderStageProgress(active_target.display_name, 6, 7,
                                                native ? "Looking for an unlock hook"
                                                       : record ? "Making a recording hook" : "Hooking the events file's events",
                                                "GameMaker scripts and events, free space in main", 0.5,
                                                keywords.size(), applet_mode);
                        if (native) {
                            // Any engine: exported symbols that unlock, or the PC list's ids passed as strings.
                            std::vector<std::string> ids;
                            for (const auto& x : last_analysis.reference) {
                                if (!x.id.empty()) ids.push_back(x.id);
                            }
                            for (const auto& x : last_analysis.achievement_ids) ids.push_back(x.text);
                            // A 32-bit Level-5 main with built-in trophy rules: the PlayStation conditions put back.
                            last_hook = level5::builtinRules(draft_id).empty() ? hook::makeNative(work_nso, ids)
                                                                               : hook::makeLevel5(work_nso, draft_id);
                            if (!events_why.empty()) last_hook.log.push_back("events file: " + events_why);
                            recordingInstead(last_hook, work_nso, std::vector<u8>());
                        } else if (record) {
                            // The game's own achievement script by name (PC list ids, then ids found in the game),
                            // else the recording hook. A file that says "record" always records.
                            std::vector<std::string> ids;
                            for (const auto& x : last_analysis.reference) {
                                if (!x.id.empty()) ids.push_back(x.id);
                            }
                            for (const auto& x : last_analysis.achievement_ids) ids.push_back(x.text);
                            last_hook = events_text.empty() ? hook::makeGameMaker(work_nso, ids, &last_analysis.gm_script)
                                                                : hook::makeRecord(work_nso, event_metadata);
                        } else {
                            last_hook = hook::makeEvents(work_nso, events, event_metadata);
                        }
                        hook_tried = true;
                        // Names from the PC list: the line's id, without probe_ and a _2.. suffix.
                        for (auto& ach : last_hook.achievements) {
                            std::string id = ach.name;
                            if (id.rfind("probe_", 0) == 0) id = id.substr(6);
                            for (int pass = 0; pass < 2; ++pass) {
                                for (const auto& x : last_analysis.reference) {
                                    if (x.id == id && ach.display.empty()) {
                                        ach.display = x.name;
                                        ach.desc = x.desc;
                                        ach.hidden = x.hidden;
                                    }
                                }
                                const size_t us = id.rfind('_');
                                if (us == std::string::npos || us + 1 >= id.size() ||
                                    id.find_first_not_of("0123456789", us + 1) != std::string::npos) break;
                                id = id.substr(0, us);
                            }
                        }
                        nameByNumber(last_hook, last_analysis);
                        if (psnListWanted(last_hook, last_analysis)) {
                            ui::renderStageProgress(active_target.display_name, 6, 7, "Getting the trophy names",
                                                    "PlayStation list from TrueTrophies", 0.9, keywords.size(), applet_mode);
                            psnListFor(last_hook, last_analysis,
                                       active_target.title_name.empty() ? active_target.display_name : active_target.title_name,
                                       draft_id, active_target.english_name);
                        }
                        if (!last_analysis.reference.empty() && !last_hook.achievements.empty()) {
                            size_t named = 0;
                            for (const auto& a : last_hook.achievements) named += !a.display.empty();
                            hook::addCheck(last_hook, "PC list", named > 0,
                                           "matched " + std::to_string(named) + "/" + std::to_string(last_analysis.reference.size()) +
                                               " PC / PS4 ids (" + std::to_string(last_hook.achievements.size()) + " hooked)");
                        }
                        if (!md_cache_note.empty() && !last_hook.ok) hook::addCheck(last_hook, "metadata cache", false, md_cache_note);
                        hook::summarize(last_hook);
                        std::vector<u8>().swap(event_metadata);
                        hook::verify(work_nso, last_hook);
                        for (const auto& l : last_hook.log) applog::write("hook: %s", l.c_str());
                        if (last_hook.ok) {
                            hook_game = active_target.title_name.empty() ? active_target.display_name : active_target.title_name;
                            hook_package = std::string(selector::kHooksDir) + "/" + draft_id;
                            std::string werr;
                            if (!hook::writeFiles(last_hook, hook_package, draft_id, hook_game, werr)) {
                                applog::write("hook: %s", werr.c_str());
                                hook_package = "(not written: " + werr + ")";
                            }
                            applog::write("hook: ready, %zu event(s), package %s", last_hook.hooks.size(), hook_package.c_str());
                        } else {
                            applog::write("hook: none: %s", last_hook.why.c_str());
                        }
                    } else if (!hookFits(work_nso, mf, applet_mode)) {
                        if (mf) std::fclose(mf);
                        hook_why = applet_mode
                                       ? "not enough memory for this game's main in the album: start the homebrew from a game (hold R)"
                                       : "not enough memory for this game's main";
                    } else {
                        ui::renderStageProgress(active_target.display_name, 6, 7, "Looking for an unlock hook",
                                                "achievement enum, unlocking methods, free space in main", 0.5,
                                                keywords.size(), applet_mode);
                        // One allocation of the file's size (growing by doubling would need up to twice as much).
                        std::vector<u8> metadata;
                        if (mf) {
                            std::fseek(mf, 0, SEEK_END);
                            const long msize = std::ftell(mf);
                            std::fseek(mf, 0, SEEK_SET);
                            if (msize > 0) {
                                metadata.resize(static_cast<size_t>(msize));
                                metadata.resize(std::fread(metadata.data(), 1, metadata.size(), mf));
                            }
                            std::fclose(mf);   // none: Unreal
                        }
                        // Names for games that unlock by name: the PC list's ids first, then ids found in the game.
                        std::vector<std::string> ids;
                        for (const auto& r : last_analysis.reference) {
                            if (!r.id.empty()) ids.push_back(r.id);
                        }
                        const size_t list_ids = ids.size();   // numbered hooks size from these alone
                        for (const auto& s : last_analysis.achievement_ids) ids.push_back(s.text);
                        last_hook = hook::make(work_nso, metadata, ids, list_ids);
                        hook_tried = true;
                        recordingInstead(last_hook, work_nso, metadata);
                        for (auto& ach : last_hook.achievements) {
                            const RefAchievement* r = nullptr;
                            for (const auto& x : last_analysis.reference) {
                                if (last_hook.by_name && x.id == ach.name) r = &x;
                            }
                            if (!r) r = analyzer::referenceFor(last_analysis, ach.name);
                            if (r) {
                                ach.display = r->name;
                                ach.desc = r->desc;
                                ach.hidden = r->hidden;
                            }
                        }
                        nameByNumber(last_hook, last_analysis);
                        if (!last_analysis.reference.empty() && !last_hook.achievements.empty()) {
                            size_t named = 0;
                            for (const auto& a : last_hook.achievements) named += !a.display.empty();
                            hook::addCheck(last_hook, "PC list", named > 0,
                                           "matched " + std::to_string(named) + "/" + std::to_string(last_analysis.reference.size()) +
                                               " PC / PS4 ids (" + std::to_string(last_hook.achievements.size()) + " hooked)");
                        }
                        if (!md_cache_note.empty() && !last_hook.ok) hook::addCheck(last_hook, "metadata cache", false, md_cache_note);
                        hook::summarize(last_hook);
                        std::vector<u8>().swap(metadata);   // room for main again: the patch is checked against it
                        hook::verify(work_nso, last_hook);
                        for (const auto& l : last_hook.log) applog::write("hook: %s", l.c_str());
                        if (last_hook.ok) {
                            hook_game = active_target.title_name.empty() ? active_target.display_name : active_target.title_name;
                            hook_package = std::string(selector::kHooksDir) + "/" + draft_id;
                            std::string werr;
                            if (!hook::writeFiles(last_hook, hook_package, draft_id, hook_game, werr)) {
                                applog::write("hook: %s", werr.c_str());
                                hook_package = "(not written: " + werr + ")";
                            }
                            applog::write("hook: ready, %zu method(s), %zu achievements, package %s",
                                          last_hook.hooks.size(), last_hook.achievements.size(), hook_package.c_str());
                        } else {
                            applog::write("hook: none: %s", last_hook.why.c_str());
                        }
                    }
                }

                // Stage 7: Reports + TrophyNX draft list
                ui::renderStageProgress(active_target.display_name, 7, 7,
                                        "Writing reports and the TrophyNX draft",
                                        last_paths.draft_json, 0.5, keywords.size(), applet_mode);
                std::string report_err;
                const std::string game_name = active_target.title_name.empty() ? active_target.display_name
                                                                               : active_target.title_name;
                if (!scanner::writeReports(active_target, last_nso_res, last_scan_res,
                                           last_paths.keyword_txt, last_paths.keyword_json, report_err) ||
                    !analyzer::writeReport(last_paths.analysis_txt, game_name, active_target.id,
                                           last_nso_res, last_analysis, report_err) ||
                    !analyzer::writeTrophyDraft(last_paths.draft_json, draft_id, game_name,
                                                last_analysis, report_err)) {
                    last_error_stage = "Step 7: Write reports";
                    last_error_msg = report_err;
                    applog::write("error: %s: %s", last_error_stage.c_str(), last_error_msg.c_str());
                    state = ScreenState::ErrorView;
                    dirty = true;
                    continue;
                }

                // The hook's verdict and checks, at the end of the analysis report.
                if (hook_tried || !hook_why.empty()) {
                    if (FILE* rf = std::fopen(last_paths.analysis_txt.c_str(), "ab")) {
                        std::fprintf(rf, "\n== Unlock hook ==\n%s\n",
                                     last_hook.ok ? ("made: " + last_hook.enum_name).c_str()
                                                  : ("none: " + (last_hook.why.empty() ? hook_why : last_hook.why)).c_str());
                        for (const auto& c : last_hook.checks) {
                            std::fprintf(rf, "  %-6s %s: %s\n", c.ok ? "ok" : "FAIL", c.name.c_str(), c.detail.c_str());
                        }
                        std::fclose(rf);
                    }
                }

                // The decompressed copy can be 100+ MB: drop it. main_copy.nso stays, for Ghidra / PC tools.
                std::remove(work_bin.c_str());

                applog::write("done: %zu ids, %zu save hints, %zu keys, %zu symbols; draft %s",
                              last_analysis.achievement_ids.size(), last_analysis.save_hints.size(),
                              last_analysis.key_candidates.size(), last_analysis.symbols.size(),
                              last_paths.draft_json.c_str());
                result_tabs = ui::buildResultTabs(active_target, last_nso_res, last_scan_res,
                                                  last_analysis, last_paths);
                hook_tab = 0;
                if (hook_tried || active_target.title_id) {
                    // after Achievements
                    hook_tab = std::min<size_t>(2, result_tabs.size());
                    result_tabs.insert(result_tabs.begin() + hook_tab, ui::ResultTab());
                    refreshHookTab();
                }
                result_tab = 0;
                line_scroll = 0;
                state = ScreenState::ScanResults;
                dirty = true;
            }
        } else if (state == ScreenState::ScanResults) {
            const bool on_hook = hook_tab != 0 && result_tab == hook_tab;
            if (!on_hook || (kDown & (HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_B))) {
                hook_confirm = false;
            }
            if (on_hook && last_hook.ok && (kDown & HidNpadButton_Y)) {
                const bool inst = hook::installed(last_hook, "sdmc:", hook_tid);
                if (!hook_confirm) {
                    hook_confirm = true;
                    hook_status = inst ? "Press Y again to UNINSTALL the hook (delete the patch, take its part out of TrophyNX's list)"
                                       : "Press Y again to INSTALL the hook on the SD card";
                } else {
                    hook_confirm = false;
                    std::string err;
                    if (inst) {
                        hook_status = hook::uninstall(last_hook, "sdmc:", hook_tid, err)
                                          ? "Uninstalled. Restart the game to run it unpatched."
                                          : "Uninstall failed: " + err;
                    } else {
                        hook::MergeStats ms;
                        if (hook::install(last_hook, "sdmc:", hook_tid, hook_game, err, &ms)) {
                            char b[256];
                            std::snprintf(b, sizeof(b),
                                          "Installed. TrophyNX's list: %zu kept, %zu added by the hook, %zu took the hook's rule, "
                                          "%zu kept their own rule (the hook's is beside it).",
                                          ms.kept, ms.added, ms.filled, ms.beside);
                            hook_status = b;
                            if (ms.left_out || ms.alt) {
                                std::snprintf(b, sizeof(b), " Not in the list: %zu name(s) matching no achievement, %zu second name(s).",
                                              ms.left_out, ms.alt);
                                hook_status += b;
                            }
                            hook_status += " Restart the game.";
                        } else {
                            hook_status = "Install failed: " + err;
                        }
                    }
                    applog::write("hook: %s", hook_status.c_str());
                }
                refreshHookTab();
                line_scroll = 0;
                dirty = true;
            }
            if (kDown & HidNpadButton_B) {
                state = ScreenState::GameList;
                dirty = true;
            } else if (!result_tabs.empty()) {
                if (kDown & (HidNpadButton_R | HidNpadButton_ZR)) {
                    result_tab = (result_tab + 1) % result_tabs.size();
                    line_scroll = 0;
                    dirty = true;
                } else if (kDown & (HidNpadButton_L | HidNpadButton_ZL)) {
                    result_tab = (result_tab + result_tabs.size() - 1) % result_tabs.size();
                    line_scroll = 0;
                    dirty = true;
                }
                const size_t n = result_tabs[result_tab].lines.size();
                const size_t max_scroll = (n > ui::kResultVisibleRows) ? (n - ui::kResultVisibleRows) : 0;
                if (press_up && line_scroll > 0) {
                    --line_scroll;
                    dirty = true;
                } else if (press_down && line_scroll < max_scroll) {
                    ++line_scroll;
                    dirty = true;
                } else if (kDown & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
                    line_scroll = std::min(max_scroll, line_scroll + ui::kResultVisibleRows);
                    dirty = true;
                } else if (kDown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
                    line_scroll = (line_scroll > ui::kResultVisibleRows) ? line_scroll - ui::kResultVisibleRows : 0;
                    dirty = true;
                }
            }
        } else if (state == ScreenState::ErrorView) {
            if (kDown & HidNpadButton_B) {
                state = ScreenState::GameList;
                dirty = true;
            }
        } else if (state == ScreenState::MemSearch) {
            const memscreen::Step step = memscreen::update(kDown, press_up, press_down);
            if (step == memscreen::Step::Leave) {
                memscreen::close();
                state = ScreenState::GameList;
                dirty = true;
            } else if (step == memscreen::Step::Redraw) {
                dirty = true;
            }
        } else if (state == ScreenState::SteamPick) {
            if (!steam_apps.empty() && press_up) {
                steam_sel = steam_sel == 0 ? steam_apps.size() - 1 : steam_sel - 1;
                dirty = true;
            } else if (!steam_apps.empty() && press_down) {
                steam_sel = (steam_sel + 1) % steam_apps.size();
                dirty = true;
            }
            if ((kDown & HidNpadButton_A) && !steam_apps.empty()) {
                const steam::App& app = steam_apps[steam_sel];
                ui::renderSteamPick(steam_game, steam_term, steam_apps, steam_sel,
                                    "Downloading the achievements of " + app.name + "...", keywords.size(), applet_mode);
                if (steamFetch(app)) {
                    state = ScreenState::GameList;
                } else {
                    steam_msg = status_banner;   // stay: pick another one or search again
                }
                dirty = true;
            } else if (kDown & HidNpadButton_X) {
                std::string name, why;
                if (ui::keyboard("Steam name of " + steam_game, steam_term, name, why)) {
                    steam_term = name;
                    ui::renderSteamPick(steam_game, steam_term, {}, 0, "Asking Steam about \"" + name + "\"...",
                                        keywords.size(), applet_mode);
                    std::vector<steam::App> found;
                    if (steam::searchApps(name, found, why)) {
                        steam_apps = found;
                        const int exact = steam::pick(name, steam_apps, why);
                        steam_sel = exact >= 0 ? static_cast<size_t>(exact) : 0;
                        steam_msg = steam_apps.empty() ? "No Steam game is called \"" + name + "\"." : "";
                    } else {
                        steam_msg = why;
                    }
                    applog::write("steam: search \"%s\": %zu result(s)", name.c_str(), steam_apps.size());
                } else {
                    steam_msg = why;
                }
                dirty = true;
            } else if (kDown & HidNpadButton_B) {
                status_banner = "Steam list: cancelled";
                state = ScreenState::GameList;
                dirty = true;
            }
        }

        if (dirty) {
            switch (state) {
                case ScreenState::GameList:
                    ui::renderGameList(targets, selected_idx, list_scroll,
                                       status_banner, keywords.size(), applet_mode);
                    break;
                case ScreenState::ScanResults:
                    ui::renderResults(active_target, result_tabs, result_tab, line_scroll,
                                      keywords.size(), applet_mode,
                                      (hook_tab && result_tab == hook_tab && last_hook.ok)
                                          ? (hook_confirm ? "\x1b[33m[Y]\x1b[0m Confirm  " : "\x1b[32m[Y]\x1b[0m Install/Uninstall  ")
                                          : "");
                    break;
                case ScreenState::ErrorView:
                    ui::renderError(active_target.display_name, last_error_stage,
                                    last_error_msg, keywords.size(), applet_mode);
                    break;
                case ScreenState::MemSearch:
                    memscreen::render(keywords.size(), applet_mode);
                    break;
                case ScreenState::SteamPick:
                    ui::renderSteamPick(steam_game, steam_term, steam_apps, steam_sel, steam_msg, keywords.size(),
                                        applet_mode);
                    break;
            }
            dirty = false;
        }

        // Wait for next frame cleanly (vsync / console frame pacing)
        svcSleepThread(16'666'667ULL);
    }

    memscreen::close();
    ui::exit();
    return 0;
}
