#pragma once

// Batch pipeline (PC only): finding the games in an input folder and identifying each one.
//
// A game is a folder holding its main (main_copy.nso as TrophyScout copies it to work/<TID>/, or main, main.nso,
// exefs/main) and, optionally: global-metadata.dat, global-metadata.mem.dat + .mem.build (the memory copy and the
// build it belongs to), romfs/ (extracted game files), control.nacp, info.txt (title: / version: / title_id: /
// steam_appid: lines), list.txt (reference list), events.txt (GameMaker), saves/<snapshot>/, validation.txt, and from a
// recording on the console: hook.txt (the installed hook's description) and observations.txt (labelled checks, observe.h).
// The input folder is either one such folder or a folder of them (switch-output/work/ works as is).
#include "types.h"

#include <string>
#include <vector>

namespace scout {

struct Signal {
    std::string signal;   // "folder name", "control.nacp", "info.txt", "main build id"
    std::string value;
    std::string source;   // the file it came from
};

struct GameInput {
    std::string dir, folder;
    std::string id;                 // report key: title id, else BUILD-<16 hex>, else the folder name
    std::string title_id, title, version, build_id, steam_appid;
    std::vector<Signal> identified_by;

    std::string main_path, main_format;   // format: nso, nro, elf, nca, unknown, missing
    std::string metadata_path, metadata_mem_path, metadata_mem_build;
    std::string romfs_dir, nacp_path, info_path, events_path, validation_path, saves_dir;
    std::string observations_path, hook_info_path;   // recording checks from the console, and the hook they belong to
    std::vector<std::string> list_paths;  // reference lists in the game's folder

    bool eligible = false;
    std::string why_not;
};

struct DiscoverOptions {
    std::string input;
    std::string events_dir;       // <dir>/<TID>.txt (switch-output/events)
    std::string saves_dir;        // <dir>/<id>/<snapshot>/
    std::string validation_dir;   // <dir>/<id>.txt
};

std::vector<GameInput> discover(const DiscoverOptions& o, std::vector<std::string>& warnings);

// Identity / format helpers, exposed for the tests.
std::string mainFormat(const std::string& path);
bool parseNacp(const std::string& bytes, std::string& title, std::string& version, std::string& owner_tid);
bool isTitleId(const std::string& s);

// Hash of everything a game's result depends on: its inputs (content), the extra files given (reference lists)
// and the tool version. Unchanged hash + existing report = nothing to redo.
std::string fingerprint(const GameInput& g, const std::vector<std::string>& extra_files, const std::string& tool_version);

bool readFile(const std::string& path, std::string& out, size_t max_bytes = 64u << 20);
bool writeFile(const std::string& path, const std::string& data);   // creates the folders
bool fileExists(const std::string& path);
u64 fnv1a64(const std::string& s, u64 h = 1469598103934665603ull);
std::vector<std::string> listFiles(const std::string& dir, bool recursive);   // sorted, '/' separated, relative

} // namespace scout
