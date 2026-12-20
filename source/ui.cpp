#include "ui.h"
#include "analyzer.h"
#include "game_selector.h"
#include "hook.h"
#include "nso.h"
#include "scanner.h"
#include "tnxport.h"

#include <switch.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace ui {

namespace {

const char* sourceTag(GameSourceType t) {
    switch (t) {
        case GameSourceType::SdDirectory:    return "SD-DIR";
        case GameSourceType::SdFile:         return "SD-NSO";
        case GameSourceType::SdPackageNsp:   return "NSP   ";
        case GameSourceType::SdPackageXci:   return "XCI   ";
        case GameSourceType::InstalledTitle: return "TITLE ";
    }
    return "OTHER ";
}

void drawDivider(char ch = '-') {
    char line[kConsoleCols + 1];
    std::fill_n(line, kConsoleCols - 1, ch);
    line[kConsoleCols - 1] = '\0';
    std::printf("%s\n", line);
}

void renderHeader(const char* subtitle, size_t keyword_count, bool applet_mode) {
    consoleClear();
    std::printf("\x1b[1;36mTrophyScout\x1b[0m - main analyzer for TrophyNX              ");
    if (applet_mode) {
        std::printf("\x1b[33m[Applet Mode]\x1b[0m\n");
    } else {
        std::printf("\x1b[32m[Full RAM]\x1b[0m\n");
    }
    std::printf("\x1b[37m%-54s\x1b[0m | Keywords: \x1b[32m%zu\x1b[0m\n",
                fitText(subtitle, 54).c_str(), keyword_count);
    drawDivider('=');
}

void moveToRow(int row) {
    std::printf("\x1b[%d;1H", row);
}

void drawProgressBar(double progress_01, int width) {
    if (progress_01 < 0.0) progress_01 = 0.0;
    if (progress_01 > 1.0) progress_01 = 1.0;
    int filled = static_cast<int>(progress_01 * width + 0.5);
    std::printf("[");
    for (int i = 0; i < width; ++i) {
        std::putchar(i < filled ? '#' : '.');
    }
    std::printf("] %3d%%", static_cast<int>(progress_01 * 100.0 + 0.5));
}

} // namespace

void init() {
    consoleInit(NULL);
}

void exit() {
    consoleExit(NULL);
}

bool isAppletMode() {
    AppletType at = appletGetAppletType();
    return at != AppletType_Application && at != AppletType_SystemApplication;
}

std::string fitText(const std::string& text, size_t max_len) {
    if (max_len == 0) return "";
    if (text.size() <= max_len) return text;
    if (max_len <= 3) return text.substr(0, max_len);
    return text.substr(0, max_len - 3) + "...";
}

void renderGameList(const std::vector<GameTarget>& targets,
                    size_t selected_idx,
                    size_t scroll_offset,
                    const std::string& status_banner,
                    size_t keyword_count,
                    bool applet_mode) {
    renderHeader("Select a game/binary to unpack and scan", keyword_count, applet_mode);

    if (!status_banner.empty()) {
        std::printf("\x1b[36m%s\x1b[0m\n", fitText(status_banner, 78).c_str());
    } else {
        std::printf("SD roots: sdmc:/switch/TrophyScout/{games,input}/\n");
    }
    drawDivider('-');

    if (targets.empty()) {
        std::printf("\n\x1b[33mNo games or NSO binaries found.\x1b[0m\n\n");
        std::printf("Installed games are listed automatically (main is read from the game).\n");
        std::printf("Dumped 'main' binaries can also go in:\n");
        std::printf("  sdmc:/switch/TrophyScout/games/<TITLEID or name>/main\n");
        std::printf("or directly in:\n");
        std::printf("  sdmc:/switch/TrophyScout/input/\n");
    } else {
        const size_t end = std::min(targets.size(), scroll_offset + kListVisibleRows);
        for (size_t i = scroll_offset; i < end; ++i) {
            const GameTarget& t = targets[i];
            const bool sel = (i == selected_idx);
            const char* ready = t.has_main ? "*" : " ";

            if (sel) {
                std::printf("\x1b[7m> [%s] %s %-60s\x1b[0m\n",
                            sourceTag(t.source_type),
                            ready,
                            fitText(t.display_name, 60).c_str());
            } else {
                const char* color = t.has_main ? "\x1b[32m" : "\x1b[90m";
                std::printf("  %s[%s] %s\x1b[0m %-60s\n",
                            color,
                            sourceTag(t.source_type),
                            ready,
                            fitText(t.display_name, 60).c_str());
            }
        }

        moveToRow(33);
        drawDivider('-');
        const GameTarget& cur = targets[selected_idx];
        std::printf("Item %zu/%zu | ID: %-22s | Main: %s\n",
                    selected_idx + 1,
                    targets.size(),
                    fitText(cur.id, 22).c_str(),
                    !cur.has_main ? "\x1b[33mNo extracted main\x1b[0m"
                                  : (cur.from_exefs ? "\x1b[32mFrom the game\x1b[0m" : "\x1b[32mDumped file\x1b[0m"));
        std::printf("Src : %s\n",
                    fitText(cur.has_main ? cur.resolved_main_path : cur.source_path, 72).c_str());
    }

    // A message too long for the top line (a Steam fetch's error, with the candidates) in full above the keys.
    if (status_banner.size() > 78) {
        moveToRow(37);
        size_t pos = 0;
        for (int row = 0; row < 5 && pos < status_banner.size(); ++row) {
            size_t end = std::min(status_banner.size(), pos + 78);
            const size_t sp = end < status_banner.size() ? status_banner.rfind(' ', end) : std::string::npos;
            if (sp != std::string::npos && sp > pos) end = sp;
            std::printf("\x1b[36m%s\x1b[0m\n", status_banner.substr(pos, end - pos).c_str());
            pos = end;
            while (pos < status_banner.size() && status_banner[pos] == ' ') ++pos;
        }
    }
    moveToRow(42);
    drawDivider('=');
    std::printf("\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[A]\x1b[0m Analyze  \x1b[32m[X]\x1b[0m Keywords  \x1b[32m[Y]\x1b[0m Rescan  \x1b[32m[-]\x1b[0m Check game  \x1b[32m[+]\x1b[0m Exit\n");
    std::printf("\x1b[32m[R]\x1b[0m Steam list  \x1b[32m[L]\x1b[0m Memory search  \x1b[32m[ZL]\x1b[0m Update  (* = main available)");
    consoleUpdate(NULL);
}

void renderStageProgress(const std::string& game_name,
                         int stage_num,
                         int total_stages,
                         const std::string& stage_title,
                         const std::string& detail,
                         double progress_01,
                         size_t keyword_count,
                         bool applet_mode) {
    renderHeader("Processing selected target...", keyword_count, applet_mode);

    std::printf("\nTarget : \x1b[1;37m%s\x1b[0m\n\n", fitText(game_name, 68).c_str());
    std::printf("Stage %d/%d : \x1b[36m%s\x1b[0m\n\n",
                stage_num, total_stages, fitText(stage_title, 65).c_str());

    std::printf("Progress  : ");
    drawProgressBar(progress_01, 46);
    std::printf("\n\n");

    if (!detail.empty()) {
        std::printf("Status    : %s\n", fitText(detail, 66).c_str());
    }

    moveToRow(43);
    drawDivider('=');
    std::printf("Please wait... Do not remove the SD card.");
    consoleUpdate(NULL);
}

namespace {

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

// Word-wraps text to the console width, `indent` spaces on the following lines.
void addWrapped(std::vector<std::string>& out, const std::string& text, size_t indent = 2, size_t width = 78) {
    size_t pos = 0;
    bool first = true;
    while (pos < text.size()) {
        const size_t room = width - (first ? 0 : indent);
        size_t end = std::min(text.size(), pos + room);
        if (end < text.size()) {
            const size_t sp = text.rfind(' ', end);
            if (sp != std::string::npos && sp > pos) end = sp;
        }
        out.push_back((first ? "" : std::string(indent, ' ')) + text.substr(pos, end - pos));
        pos = end;
        while (pos < text.size() && text[pos] == ' ') ++pos;
        first = false;
    }
}

std::string addr(u64 v) { return fmt("0x%08llX", static_cast<unsigned long long>(v)); }

// Where a string was found, in 10 columns: its address in main, or the game file's name.
std::string where(const FoundString& s) {
    if (s.segment.rfind("romfs:", 0) != 0) return addr(s.address);
    const size_t slash = s.segment.rfind('/');
    std::string name = slash == std::string::npos ? s.segment : s.segment.substr(slash + 1);
    if (name.size() > 10) name = name.substr(0, 9) + "~";
    return fmt("%-10s", name.c_str());
}

} // namespace

std::vector<ResultTab> buildResultTabs(const GameTarget& target,
                                       const NsoDecompressResult& nso_res,
                                       const ScanResult& scan_res,
                                       const Analysis& a,
                                       const OutputPaths& paths) {
    std::vector<ResultTab> tabs;

    ResultTab sum;
    sum.title = "Summary";
    auto& L = sum.lines;
    L.push_back("Game     : " + fitText(target.display_name, 68));
    L.push_back("Build id : " + a.build_id + "  (" + std::to_string(nso_res.total_decompressed_size / 1024) + " KB decompressed)");
    if (a.engines.empty()) {
        L.push_back("Engine   : not recognised (native C/C++?)");
    } else {
        for (size_t i = 0; i < a.engines.size(); ++i) {
            L.push_back((i ? "           " : "Engine   : ") + a.engines[i] + "  [" + fitText(a.engine_evidence[i], 40) + "]");
        }
    }
    addWrapped(L, "Reader   : " + a.reader_guess + " - " + a.reader_reason, 11);
    L.push_back(fmt("Found    : %zu achievement ids, %zu other texts, %zu save hints, %zu key candidates",
                    a.achievement_ids.size(), a.achievement_strings.size(), a.save_hints.size(), a.key_candidates.size()));
    for (const auto& e : a.achievement_enums) {
        L.push_back(fmt("Enum     : %s, %zu achievements with their numbers (Achievements tab)", fitText(e.name, 40).c_str(),
                        e.members.size()));
    }
    if (!a.reference_source.empty()) {
        size_t matched = 0;
        for (const auto& r : a.reference) matched += !r.found.empty();
        L.push_back(fmt("Ref list : %s, %zu of %zu matched in the Switch code", fitText(a.reference_source, 36).c_str(),
                        matched, a.reference.size()));
    }
    L.push_back(fmt("Symbols  : %zu (%zu imported, %zu exported functions), %zu of interest",
                    a.symbols_total, a.symbols_imported, a.functions_exported, a.symbols.size()));
    L.push_back(fmt("Keywords : %zu match(es)%s", scan_res.matches.size(), scan_res.truncated ? " (capped)" : ""));
    L.push_back("");
    if (!a.features.empty()) {
        L.push_back("What the imports say:");
        for (const auto& f : a.features) addWrapped(L, "- " + f);
        L.push_back("");
    }
    if (!a.notes.empty()) {
        L.push_back("Notes:");
        for (const auto& n : a.notes) addWrapped(L, "- " + n);
        L.push_back("");
    }
    L.push_back("Files:");
    L.push_back("  Draft list : " + paths.draft_json);
    L.push_back("  Analysis   : " + paths.analysis_txt);
    L.push_back("  Keywords   : " + paths.keyword_txt);
    L.push_back("  main (NSO) : " + paths.main_copy);
    L.push_back("");
    addWrapped(L, "Review the draft (rules are guesses: \"_draft\": \"maybe\"), then copy it to "
                  "sdmc:/switch/TrophyNX/games/ or share it for TrophyNX's drafts/.");
    tabs.push_back(std::move(sum));

    ResultTab ach;
    size_t enum_members = 0;
    for (const auto& e : a.achievement_enums) enum_members += e.members.size();
    ach.title = fmt("Achiev. %zu", enum_members + a.achievement_ids.size());
    for (const auto& e : a.achievement_enums) {
        ach.lines.push_back(fmt("-- enum %s: %zu (complete list, with numbers) --", fitText(e.name, 40).c_str(),
                                e.members.size()));
        for (const auto& m : e.members) {
            const RefAchievement* r = analyzer::referenceFor(a, m.name);
            ach.lines.push_back(fmt("%6lld  ", static_cast<long long>(m.value)) + fitText(m.name, 34) + "  -> " +
                                (r ? fitText(r->name, 26) + (r->how == "guess" ? " (?)" : "")
                                   : fitText(analyzer::prettyAchievementName(m.name), 26)));
        }
        ach.lines.push_back("");
    }
    if (a.achievement_ids.empty() && a.achievement_enums.empty()) ach.lines.push_back("No achievement ids found.");
    if (!a.achievement_ids.empty() && !a.achievement_enums.empty()) ach.lines.push_back("-- ids found as strings --");
    for (const auto& s : a.achievement_ids) {
        ach.lines.push_back(where(s) + "  " + fitText(s.text, 46) + "  -> " +
                            fitText(analyzer::prettyAchievementName(s.text), 18));
    }
    if (!a.reference_source.empty()) {
        ach.lines.push_back("");
        ach.lines.push_back("-- reference list: " + fitText(a.reference_source, 40) + " (? = guessed match) --");
        for (const auto& r : a.reference) {
            ach.lines.push_back(fitText(r.id.empty() ? r.name : r.id, 24) + "  " + fitText(r.name, 26) + "  " +
                                (!r.found.empty() ? fitText(r.found, 20) + (r.how == "guess" ? " (?)" : r.how == "text" ? " (key)" : "")
                                 : r.seen_count ? std::string("only seen (List tab)")
                                                : std::string("NOT FOUND")));
        }
    }
    if (!a.achievement_strings.empty()) {
        ach.lines.push_back("");
        ach.lines.push_back("-- other achievement / trophy / unlock text --");
        for (const auto& s : a.achievement_strings) ach.lines.push_back(where(s) + "  " + fitText(s.text, 66));
    }
    tabs.push_back(std::move(ach));

    // Reverse search: where each entry of the PC / PS4 list shows up in the game's strings.
    if (!a.reference_source.empty()) {
        ResultTab lst;
        size_t seen = 0;
        for (const auto& r : a.reference) seen += r.seen_count > 0;
        lst.title = fmt("List %zu/%zu", seen, a.reference.size());
        lst.lines.push_back("Where each achievement of " + fitText(a.reference_source, 40) + " shows up");
        lst.lines.push_back("(its id, its name or its description, in main or the game's files)");
        for (const auto& r : a.reference) {
            lst.lines.push_back("");
            lst.lines.push_back(fitText(r.name, 40) + (r.id.empty() ? "" : "  [" + fitText(r.id, 30) + "]") +
                                (r.seen_count ? fmt("  seen %zu x", r.seen_count) : "  not seen"));
            if (!r.found.empty()) lst.lines.push_back("    matched " + fitText(r.found, 40) + " (" + r.how + ")");
            if (!r.key.empty()) lst.lines.push_back("    game key: " + fitText(r.key, 60));
            for (const auto& x : r.seen) {
                FoundString f;
                f.segment = x.where;
                f.address = x.offset;
                lst.lines.push_back(fmt("    %-5s ", x.kind.c_str()) + where(f) + "  " + fitText(x.text, 50));
            }
        }
        tabs.push_back(std::move(lst));
    }

    ResultTab fn;
    fn.title = fmt("Funcs %zu", a.symbols.size());
    if (a.symbols.empty()) fn.lines.push_back("No interesting symbols (the game may export none).");
    for (const auto& s : a.symbols) {
        const std::string where = s.imported ? std::string("import    ") : addr(s.address);
        fn.lines.push_back(fmt("%-5.5s ", s.category.c_str()) + where + " " + fitText(s.name, 61));
    }
    tabs.push_back(std::move(fn));

    ResultTab sk;
    sk.title = fmt("Saves %zu", a.save_hints.size() + a.key_candidates.size());
    sk.lines.push_back("-- save file hints --");
    if (a.save_hints.empty()) sk.lines.push_back("(none)");
    for (const auto& s : a.save_hints) sk.lines.push_back(where(s) + "  " + fitText(s.text, 66));
    sk.lines.push_back("");
    sk.lines.push_back("-- key candidates (try as AES keys; never post them publicly) --");
    if (a.key_candidates.empty()) sk.lines.push_back("(none)");
    for (const auto& s : a.key_candidates) sk.lines.push_back(where(s) + "  " + s.text);
    tabs.push_back(std::move(sk));

    ResultTab files;
    files.title = fmt("Files %zu", a.game_files.size());
    for (const auto& n : a.game_files_notes) addWrapped(files.lines, "- " + n);
    files.lines.push_back("");
    files.lines.push_back("-- files named after achievements / stats / saves (size, path) --");
    if (a.game_files.empty()) files.lines.push_back("(none)");
    for (const auto& f : a.game_files) files.lines.push_back(fitText(f, 79));
    tabs.push_back(std::move(files));

    ResultTab kw;
    kw.title = fmt("Kw %zu", scan_res.matches.size());
    if (scan_res.matches.empty()) kw.lines.push_back("No keyword matches (keywords.txt).");
    for (const auto& m : scan_res.matches) {
        kw.lines.push_back(fmt("0x%08llX %-7.7s %-12.12s ", static_cast<unsigned long long>(m.offset),
                               m.segment_name.c_str(), m.keyword.c_str()) + fitText(m.context, 45));
    }
    tabs.push_back(std::move(kw));
    return tabs;
}

void renderResults(const GameTarget& target,
                   const std::vector<ResultTab>& tabs,
                   size_t tab_idx,
                   size_t line_scroll,
                   size_t keyword_count,
                   bool applet_mode,
                   const std::string& extra_hint) {
    renderHeader(fitText("Analysis: " + target.display_name, 54).c_str(), keyword_count, applet_mode);

    for (size_t i = 0; i < tabs.size(); ++i) {
        if (i == tab_idx) std::printf("\x1b[7m %s \x1b[0m", tabs[i].title.c_str());
        else std::printf(" \x1b[36m%s\x1b[0m ", tabs[i].title.c_str());
    }
    std::printf("\n");
    drawDivider('-');

    if (tab_idx < tabs.size()) {
        const auto& lines = tabs[tab_idx].lines;
        const size_t end = std::min(lines.size(), line_scroll + kResultVisibleRows);
        for (size_t i = line_scroll; i < end; ++i) {
            std::printf("%s\n", fitText(lines[i], 79).c_str());
        }

        moveToRow(42);
        drawDivider('=');
        std::printf("\x1b[32m[L/R]\x1b[0m Tab  \x1b[32m[Up/Down]\x1b[0m Scroll  \x1b[32m[Left/Right]\x1b[0m Page  (%zu-%zu/%zu)\n",
                    lines.empty() ? 0 : line_scroll + 1, end, lines.size());
    }
    std::printf("%s\x1b[32m[B]\x1b[0m Back to List  \x1b[32m[X]\x1b[0m Reload Keywords  \x1b[32m[+]\x1b[0m Exit",
                extra_hint.c_str());
    consoleUpdate(NULL);
}

ResultTab buildHookTab(const hook::Result* r, const std::string& why, const std::string& package_dir, bool installed,
                       const std::string& status) {
    ResultTab t;
    t.title = "Hook";
    auto& L = t.lines;
    if (!status.empty()) {
        addWrapped(L, ">> " + status, 3);
        L.push_back("");
    }
    auto checks = [&]() {
        if (!r || r->checks.empty()) return;
        L.push_back("Checks:");
        for (const auto& c : r->checks) addWrapped(L, std::string(c.ok ? "  ok    " : "  FAIL  ") + c.name + ": " + c.detail, 8);
        L.push_back("");
    };
    if (!r || !r->ok) {
        L.push_back("No unlock hook for this game.");
        addWrapped(L, "Why: " + (r ? r->why : why), 5);
        L.push_back("");
        checks();
        L.push_back("Unlock hooks are made for Unity il2cpp and Unreal Engine games whose achievements");
        L.push_back("are an enum or a name passed to a method that unlocks (Cocoon: TriggerAchievementUnlock,");
        L.push_back("DQ I & II: RequestUnlockAchievement, Hollow Knight: AwardAchievement(\"KEY\")).");
        L.push_back("Other games: a recording hook (to find the events) when the game has function names, then");
        L.push_back("hooks on the events listed in switch/TrophyScout/events/<TID>.txt (id | function).");
        if (r) {
            L.push_back("");
            L.push_back("What was looked at:");
            for (const auto& l : r->log) addWrapped(L, "  " + l, 4);
        }
        return t;
    }
    L.push_back(installed ? "Installed: yes  (press Y twice to uninstall)" : "Installed: no  (press Y twice to install)");
    L.push_back("Build    : " + r->build_id_full + "  (only this version of the game)");
    L.push_back("");
    checks();
    if (r->record) {
        L.push_back("");
        L.push_back(fmt("RECORDING: %zu %s each count their runs.", r->hooks.size(),
                        r->enum_name.rfind("GameMaker", 0) == 0 ? "GameMaker events and scripts"
                                                                 : "functions named like events"));
        L.push_back("It unlocks nothing and leaves TrophyNX's list alone: it's to find the right events.");
        L.push_back("");
        L.push_back("1. Install (Y twice), restart the game, go just before the moment.");
        L.push_back("2. HOME, open TrophyScout from the album, press - on the game list (snapshot).");
        L.push_back("3. Back in the game, do nothing for a few seconds, then - again (what always runs).");
        L.push_back("4. Earn the achievement (or do what it asks), then - again: what ran only then is listed.");
        L.push_back("Repeat 3-4 for each achievement. Uninstall when done (Y twice).");
        L.push_back("Then write switch/TrophyScout/events/<TID>.txt, one line per achievement:");
        L.push_back("  ACH_ID | function name as listed  (or main+0x... ), and analyze again.");
        L.push_back("");
        addWrapped(L, "Package (README + same files, for a PC): " + package_dir, 0);
        L.push_back("");
        L.push_back("How it was made:");
        for (const auto& l : r->log) addWrapped(L, "  " + l, 4);
        return t;
    }
    L.push_back("Enum     : " + fitText(r->enum_name, 66));
    for (const auto& h : r->hooks) {
        addWrapped(L, fmt("Hooks    : %s at main+%llX, value in w%u", h.method.c_str(),
                          static_cast<unsigned long long>(h.address), h.arg_register), 11);
    }
    if (!r->reenabled.empty()) addWrapped(L, "Re-enable: " + r->reenabled + " (the port emptied them)", 11);
    if (!r->resync.empty()) addWrapped(L, "Resync   : " + r->resync + " (resends what you already earned)", 11);
    L.push_back(fmt("Memory   : bits at main+%llX, call counter (u32) at main+%llX",
                    static_cast<unsigned long long>(r->bits), static_cast<unsigned long long>(r->counter)));
    if (r->by_name && r->bits >= r->counter + 8) {
        L.push_back(fmt("By name  : the game passes names; hash of the last one at main+%llX",
                        static_cast<unsigned long long>(r->counter + 4)));
    } else if (r->by_name) {
        L.push_back("By name  : the game passes names (no room to keep the last one's hash)");
    }
    L.push_back("");
    addWrapped(L, "Install writes atmosphere/exefs_patches/TrophyScout_<id>/" + r->build_id_full +
                      ".ips and adds the hook's achievements to switch/TrophyNX/games/<id>.json: the list's own rules "
                      "stay (copy as .json.bak), uninstall takes out only what the hook added. Restart the game after. TrophyNX needs "
                      "Atmosphere's cheats on to read the bits. Only unlocks from then on are seen.", 0);
    {
        const bool has_report = hook::hasReport(*r);
        Result port_rc = 0;
        const tnxport::State port = tnxport::probe(&port_rc);
        addWrapped(L, tnxport::line(port, port_rc, has_report), 0);
    }
    addWrapped(L, "Package (README + same files, for a PC): " + package_dir, 0);
    addWrapped(L, "If TrophyNX already reads this game's save, keep its list: it sees past progress, the hook only "
                  "sees unlocks from now on. Hooks are for games whose save TrophyNX can't read (COCOON).", 0);
    L.push_back("");
    L.push_back(fmt("%zu achievements:", r->achievements.size()));
    for (const auto& a : r->achievements) {
        L.push_back(fmt("  %4lld  %s", static_cast<long long>(a.value), fitText(a.name, 30).c_str()) +
                    (a.display.empty() ? "" : "  " + fitText(a.display, 40)));
    }
    L.push_back("");
    L.push_back("How it was found:");
    for (const auto& l : r->log) addWrapped(L, "  " + l, 4);
    return t;
}

void renderSteamPick(const std::string& game_name,
                     const std::string& term,
                     const std::vector<steam::App>& apps,
                     size_t selected,
                     const std::string& message,
                     size_t keyword_count,
                     bool applet_mode) {
    renderHeader("Steam list: which game is it?", keyword_count, applet_mode);
    std::printf("Game   : %s\n", fitText(game_name, 70).c_str());
    std::printf("Search : \"%s\" - %zu result(s) on Steam\n", fitText(term, 50).c_str(), apps.size());
    drawDivider('-');
    constexpr size_t kRows = 28;
    const size_t first = selected >= kRows ? selected - kRows + 1 : 0;
    if (apps.empty()) std::printf("\n\x1b[33mNo Steam game found. Press X to search another name.\x1b[0m\n");
    for (size_t i = first; i < apps.size() && i < first + kRows; ++i) {
        const std::string line = fmt("%-10lld %s", apps[i].id, apps[i].name.c_str());
        if (i == selected) std::printf("\x1b[7m> %-76s\x1b[0m\n", fitText(line, 76).c_str());
        else std::printf("  %s\n", fitText(line, 76).c_str());
    }
    if (!message.empty()) {
        moveToRow(37);
        size_t pos = 0;
        for (int row = 0; row < 5 && pos < message.size(); ++row) {
            size_t end = std::min(message.size(), pos + 78);
            const size_t sp = end < message.size() ? message.rfind(' ', end) : std::string::npos;
            if (sp != std::string::npos && sp > pos) end = sp;
            std::printf("\x1b[36m%s\x1b[0m\n", message.substr(pos, end - pos).c_str());
            pos = end;
            while (pos < message.size() && message[pos] == ' ') ++pos;
        }
    }
    moveToRow(42);
    drawDivider('=');
    std::printf("\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[A]\x1b[0m Get this game's list  \x1b[32m[X]\x1b[0m Search another name  "
                "\x1b[32m[B]\x1b[0m Back\n");
    std::printf("Only the name you search is sent to Steam.");
    consoleUpdate(NULL);
}

void renderPanel(const std::string& subtitle,
                 const std::vector<std::string>& top,
                 const std::vector<std::string>& items,
                 size_t selected,
                 const std::string& message,
                 const std::string& keys,
                 size_t keyword_count,
                 bool applet_mode) {
    renderHeader(subtitle.c_str(), keyword_count, applet_mode);
    for (size_t i = 0; i < top.size() && i < 10; ++i) std::printf("%s\n", fitText(top[i], 78).c_str());
    drawDivider('-');
    const size_t used = std::min<size_t>(top.size(), 10) + 4;   // header (3) + divider
    const size_t rows = used < 35 ? 35 - used : 1;
    const size_t first = selected < items.size() && selected >= rows ? selected - rows + 1 : 0;
    for (size_t i = first; i < items.size() && i < first + rows; ++i) {
        if (i == selected) std::printf("\x1b[7m> %-76s\x1b[0m\n", fitText(items[i], 76).c_str());
        else std::printf("  %s\n", fitText(items[i], 76).c_str());
    }
    if (items.size() > first + rows) std::printf("  ... %zu more\n", items.size() - first - rows);
    if (!message.empty()) {
        moveToRow(37);
        size_t pos = 0;
        for (int row = 0; row < 5 && pos < message.size(); ++row) {
            size_t end = std::min(message.size(), pos + 78);
            const size_t nl = message.find('\n', pos);
            if (nl != std::string::npos && nl < end) end = nl;
            const size_t sp = end < message.size() && message[end] != '\n' ? message.rfind(' ', end) : std::string::npos;
            if (sp != std::string::npos && sp > pos) end = sp;
            std::printf("\x1b[36m%s\x1b[0m\n", message.substr(pos, end - pos).c_str());
            pos = end;
            while (pos < message.size() && (message[pos] == ' ' || message[pos] == '\n')) ++pos;
        }
    }
    moveToRow(42);
    drawDivider('=');
    std::printf("%s", keys.c_str());
    consoleUpdate(NULL);
}

bool keyboard(const std::string& header, const std::string& initial, std::string& out, std::string& why) {
    SwkbdConfig kbd;
    Result rc = swkbdCreate(&kbd, 0);
    if (R_FAILED(rc)) {
        why = "the keyboard isn't available here (opened from the album? start TrophyScout over a game, holding R)";
        return false;
    }
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, header.c_str());
    swkbdConfigSetInitialText(&kbd, initial.c_str());
    swkbdConfigSetStringLenMax(&kbd, 120);
    char buf[512] = {0};
    rc = swkbdShow(&kbd, buf, sizeof(buf));
    swkbdClose(&kbd);
    if (R_FAILED(rc)) {
        why = "the keyboard was closed, or can't open here (from the album: start TrophyScout over a game, holding R)";
        return false;
    }
    out = buf;
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty()) {
        why = "no name typed";
        return false;
    }
    return true;
}

void renderError(const std::string& game_name,
                 const std::string& stage,
                 const std::string& error_msg,
                 size_t keyword_count,
                 bool applet_mode) {
    renderHeader("Operation Failed", keyword_count, applet_mode);

    std::printf("\n\x1b[1;31m[ERROR]\x1b[0m Stage : %s\n", fitText(stage, 60).c_str());
    std::printf("        Target: %s\n\n", fitText(game_name, 60).c_str());
    drawDivider('-');
    std::printf("\n\x1b[31m");

    // Word-wrap error message cleanly at 76 columns
    size_t pos = 0;
    while (pos < error_msg.size()) {
        size_t nl = error_msg.find('\n', pos);
        size_t line_end = (nl != std::string::npos && nl - pos <= 76)
                              ? nl
                              : std::min(error_msg.size(), pos + 76);
        if (line_end < error_msg.size() && line_end != nl) {
            size_t sp = error_msg.rfind(' ', line_end);
            if (sp != std::string::npos && sp > pos) {
                line_end = sp;
            }
        }
        std::printf("  %s\n", error_msg.substr(pos, line_end - pos).c_str());
        pos = line_end;
        while (pos < error_msg.size() && (error_msg[pos] == ' ' || error_msg[pos] == '\n')) {
            ++pos;
        }
    }
    std::printf("\x1b[0m\n");

    moveToRow(42);
    drawDivider('=');
    std::printf("\x1b[32m[B]\x1b[0m Back to Game List  \x1b[32m[X]\x1b[0m Reload Keywords  \x1b[32m[+]\x1b[0m Exit");
    consoleUpdate(NULL);
}

} // namespace ui
