#pragma once

// Batch pipeline (PC only): the analysis stages, registered in one table and run in order for each game.
// Each stage wraps code the console app already uses (analyzer, engines, il2cpp, hook, reflist) and has:
//   - a prerequisite check: when it fails the stage is skipped and the missing prerequisite is reported;
//   - a run function: false = failed (the error is kept, the next stages still run);
//   - a contract (inputs -> outputs), listed by `scout_batch --stages` and in docs/BATCH.md.
#include "analyzer.h"
#include "discover.h"
#include "gamefiles.h"
#include "hook.h"
#include "nso.h"
#include "providers.h"
#include "report.h"
#include "saves.h"

#include <functional>
#include <string>
#include <vector>

namespace scout {

struct BatchOptions {
    std::string input, out;
    std::string lists_dir, events_dir, saves_dir, validation_dir;
    std::string retarget_dir;             // --retarget: hook.txt of an earlier build (<dir>/<TID>/hook.txt or <TID>.txt)
    size_t max_games = 0;                 // 0: all
    std::vector<std::string> filters;     // substrings of id / title / folder (case ignored)
    bool force = false, resume = false, verbose = false, dry_run = false;
    bool overwrite_reviewed = false;      // explicit permission to replace a draft edited by hand
    bool hooks = true;                    // --no-hooks: skip the hook stage (slow on big mains)
    bool text = true, json = true;        // human-readable outputs (report.json is always written: resume needs it)
};

struct Context {
    const GameInput& g;
    const BatchOptions& o;
    Report& r;
    std::string game_out;     // <out>/games/<id>
    std::string prev_draft_hash;   // hash of the draft the last run wrote (state.json), to spot hand edits
    std::string crashed_stage;     // the stage a previous run stopped in (resume): not run again
    std::function<void(const std::string& stage)> on_stage;   // called before each stage (state.json)
    std::function<void(const std::string& line)> log;         // verbose output

    NsoDecompressResult layout;
    Analysis a;
    bool main_ok = false;
    std::vector<u8> metadata;
    std::string metadata_from;
    ListResolution lists;
    std::vector<hook::EventSpec> events;
    bool record = false;
    hook::Result hook;
    bool hook_tried = false;
    SaveReport saves;
    bool saves_done = false;
    std::string draft_written;     // path, or empty
    std::string draft_hash;

    Context(const GameInput& gi, const BatchOptions& oi, Report& ri) : g(gi), o(oi), r(ri) {}
    bool engine(const char* name) const;
};

struct Stage {
    const char* name;
    int version;
    const char* contract;
    // "" = run; "missing: ..." = a prerequisite the user can supply (reported); "n/a: ..." = doesn't apply.
    std::string (*prerequisite)(const Context& c);
    bool (*run)(Context& c, std::string& result);    // result: one line; on false, the error
};

const std::vector<Stage>& registry();
std::string toolVersion();   // pipeline version + every stage's name:version: part of each game's fingerprint

// Runs every stage for one game into c.r (identity filled first). Never stops early on a failed stage.
void runGame(Context& c);
// The game section of a report, from discovery alone (also for games that can't be analyzed).
void fillIdentity(const GameInput& g, Report& r);

// TrophyNX list checks (the format this repo's generators write: analyzer::writeTrophyDraft, hook::trophyList).
// errors: malformed or duplicate ids; warnings: rule types or fields this repo doesn't generate (TrophyNX's own
// schema isn't in this repository: see docs/BATCH.md).
bool checkTrophyList(const std::string& text, std::vector<std::string>& errors, std::vector<std::string>& warnings);

// GameFiles over an extracted RomFS folder, for engines::scanGameFiles.
GameFiles folderGameFiles(const std::string& root);

} // namespace scout
