// scout_batch: TrophyScout's analysis over a folder of games, on a PC. docs/BATCH.md documents every option and
// output. Built and run by tools/batch.sh (Docker devkitpro/devkita64, or any g++ with C++17).
//
//   scout_batch <input dir> <out dir> [options]
#include "batch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static void usage() {
    std::fprintf(stderr,
                 "usage: scout_batch <input dir> <out dir> [options]\n"
                 "  <input dir>            one game folder, or a folder of them (switch-output/work works as is)\n"
                 "  --lists DIR            reference lists (lists/<TID>.txt, tools/fetch_steam.py)\n"
                 "  --events DIR           GameMaker events files (<TID>.txt)\n"
                 "  --saves DIR            save snapshots (<id>/<snapshot>/)\n"
                 "  --validation DIR       validation records (<id>.txt)\n"
                 "  --retarget DIR         hook.txt of an earlier build (<TID>/hook.txt or <TID>.txt): where its hooks\n"
                 "                         are in this main (unique, ambiguous or missing; never guessed)\n"
                 "  --game TEXT            only games whose id, title or folder contains TEXT (repeatable)\n"
                 "  --max N                at most N games\n"
                 "  --force                re-analyze even when inputs and tool are unchanged\n"
                 "  --resume               continue the interrupted batch (skips the stage a game stopped in)\n"
                 "  --dry-run              show what would run and what would be written; write nothing\n"
                 "  --format json|text|both  human-readable outputs (report.json is always written)\n"
                 "  --no-hooks             skip the hook stage\n"
                 "  --overwrite-reviewed   allow replacing drafts edited by hand or marked _reviewed\n"
                 "  --verbose              every stage's result\n"
                 "  --stages               list the stages and their contracts, then exit\n");
}

int main(int argc, char** argv) {
    scout::BatchOptions o;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--stages") {
            for (const auto& s : scout::registry()) std::printf("%-18s v%d  %s\n", s.name, s.version, s.contract);
            std::printf("tool: %s\n", scout::toolVersion().c_str());
            return 0;
        } else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a == "--lists") {
            o.lists_dir = value("--lists");
        } else if (a == "--events") {
            o.events_dir = value("--events");
        } else if (a == "--saves") {
            o.saves_dir = value("--saves");
        } else if (a == "--validation") {
            o.validation_dir = value("--validation");
        } else if (a == "--retarget") {
            o.retarget_dir = value("--retarget");
        } else if (a == "--game") {
            o.filters.push_back(value("--game"));
        } else if (a == "--max") {
            o.max_games = std::strtoul(value("--max"), nullptr, 10);
        } else if (a == "--force") {
            o.force = true;
        } else if (a == "--resume") {
            o.resume = true;
        } else if (a == "--dry-run") {
            o.dry_run = true;
        } else if (a == "--verbose" || a == "-v") {
            o.verbose = true;
        } else if (a == "--no-hooks") {
            o.hooks = false;
        } else if (a == "--overwrite-reviewed") {
            o.overwrite_reviewed = true;
        } else if (a == "--format") {
            const std::string f = value("--format");
            if (f != "json" && f != "text" && f != "both") {
                std::fprintf(stderr, "--format: json, text or both\n");
                return 2;
            }
            o.json = f != "text";
            o.text = f != "json";
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            usage();
            return 2;
        } else if (positional == 0) {
            o.input = a;
            ++positional;
        } else if (positional == 1) {
            o.out = a;
            ++positional;
        } else {
            usage();
            return 2;
        }
    }
    if (o.input.empty() || o.out.empty()) {
        usage();
        return 2;
    }
    if (o.force && o.resume) {
        std::fprintf(stderr, "--force and --resume together: --force re-runs everything, so --resume is ignored\n");
        o.resume = false;
    }
    return scout::runBatch(o);
}
