#pragma once

// Reads a decompressed main (the output of nso::parseAndDecompressNso) the way a TrophyNX list author would:
// which engine made the game, the achievement ids left in its code, the save files it names, the functions it
// exports and the SDK functions it imports (save data, crypto...), and strings that could be save keys.
// The result becomes a report and a draft list in TrophyNX's game format (to review, never ready-made).
// Portable: no libnx, so tests/host_test.cpp runs it on a PC.

#include "gmvm.h"
#include "nso.h"

#include <functional>
#include <unordered_set>

#include <string>
#include <vector>

struct FoundString {
    std::string text;
    u64 file_offset = 0;      // in the decompressed binary
    std::string segment;      // ".rodata", ".data"...
    u64 address = 0;          // module address (main base + this)
};

struct FoundSymbol {
    std::string name;         // demangled when possible
    std::string raw;          // as in .dynstr
    std::string category;     // "achievement", "save", "crypto", "sdk"
    u64 address = 0;          // 0 for imports
    bool imported = false;
    bool function = false;
};

// An enum of the game's code whose name says achievements (Cocoon's TrophyId...): its members are the list.
struct EnumMember {
    std::string name;
    s64 value = 0;
};
struct AchievementEnum {
    std::string name;        // "Namespace.TrophyId"
    std::string where;       // file it came from
    std::vector<EnumMember> members;
};

// Where a reference achievement's id, name or description shows up among the strings the analysis read
// (main, UTF-16 literals, the game's files): the reverse search (reflist::Finder).
struct RefSighting {
    std::string kind;        // "id", "id~" (same words), "name", "desc"
    std::string text;        // the string it was in (cut to 120)
    std::string where;       // ".rodata", "romfs:/Data/loc/en.json"...
    u64 offset = 0;          // in main's file / in that file (0 when unknown)
    std::string beside;      // the identifier next to a name / description (its localisation key), if any
};

// An achievement of the same game on PC / PS4 (reference list), and what it matched in the Switch code.
struct RefAchievement {
    std::string id, name, desc;
    bool hidden = false;
    std::string found;       // enum member / id it matched, empty = not found in the Switch code
    std::string how;         // "id", "name", "guess", "number", "text" (by the key beside its name in the game's files)
    std::vector<RefSighting> seen;   // first sightings (at most reflist::kMaxSightings)
    size_t seen_count = 0;           // all of them
    std::string key;                 // the game's own key for it, from the identifiers beside its name / description
};

struct Analysis {
    bool success = false;
    std::string error;

    std::string build_id;            // first 8 bytes in hex, as cheats / TrophyNX memory rules name a version
    std::vector<std::string> engines;          // "Unity (il2cpp)", "Unreal Engine"...
    std::vector<std::string> engine_evidence;  // the string that gave each engine away
    std::vector<std::string> features;         // what the imports say: "mounts its save with nn::fs::MountSaveData"...
    std::string reader_guess;                  // a TrophyNX reader to start from
    std::string reader_reason;
    std::vector<std::string> notes;            // where to look next

    std::vector<FoundString> achievement_ids;     // identifier-like: ACH_BOSS_1, NEW_ACHIEVEMENT_1_5, Trophy_Gold...
    std::vector<FoundString> achievement_strings; // any other text about achievements / trophies / unlocks
    std::vector<FoundString> save_hints;          // file names and save mount paths
    std::vector<FoundString> key_candidates;      // 16/24/32-char strings that look like AES keys or passwords
    std::vector<FoundSymbol> symbols;             // interesting dynamic symbols
    std::vector<AchievementEnum> achievement_enums; // complete lists, with each trophy's number
    std::string reference_source;                 // "Steam 1497440 COCOON", empty = no reference list
    std::vector<RefAchievement> reference;
    // Called with every string read (main and the game's files) while set: the reverse search of a reference
    // list (reflist::Finder). Cleared once the list is applied.
    std::function<void(const std::string& s, const std::string& where, u64 offset)> string_observer;

    std::vector<std::string> game_files;          // game files worth a look (achievement / save / stats names)
    std::vector<std::string> game_files_notes;    // what was read from the game's files, or why not
    gmvm::Script gm_script;                       // GameMaker bytecode: the unlock script in game.win

    u64 strings_seen = 0;
    size_t symbols_total = 0;
    size_t symbols_imported = 0;
    size_t functions_exported = 0;
};

namespace analyzer {

inline constexpr size_t kMaxAchievementIds     = 1000;
inline constexpr size_t kMaxAchievementStrings = 1000;
inline constexpr size_t kMaxSaveHints          = 300;
inline constexpr size_t kMaxKeyCandidates      = 100;
inline constexpr size_t kMaxSymbolsPerCategory = 400;

// Classifies strings into an Analysis (engine markers, achievement ids / texts, save hints, key candidates),
// skipping ones already there. Used for main and for the game's files.
class StringCollector {
public:
    explicit StringCollector(Analysis& a);
    // where: ".rodata", "romfs:/Data/.../global-metadata.dat"...; address: module address or file offset.
    void onString(const std::string& s, const std::string& where, u64 file_offset, u64 address);
    void addEngine(const std::string& engine, const std::string& evidence);
    // A token from a file that defines achievements (achievements.json...): an id even without the word.
    void onIdCandidate(const std::string& s, const std::string& where, u64 file_offset);
    // A name / description from such a file ("Shrug It Off").
    void onAchievementText(const std::string& s, const std::string& where, u64 file_offset);

private:
    void add(std::vector<FoundString>& out, std::unordered_set<std::string>& seen, size_t cap,
             const std::string& s, const std::string& where, u64 file_offset, u64 address);
    Analysis& a_;
    std::unordered_set<std::string> ids_, texts_, saves_, keys_;
};

// (Re)computes reader_guess, reader_reason and the notes from what was found.
void guessReader(Analysis& a);

// observer: see Analysis::string_observer (kept in the result, for the game's files).
Analysis analyze(const std::string& decompressed_bin_path,
                 const NsoDecompressResult& layout,
                 const std::function<void(double progress_01, const std::string& what)>& progress_cb = nullptr,
                 std::function<void(const std::string&, const std::string&, u64)> observer = nullptr);

// Plain-text report of everything found.
bool writeReport(const std::string& path,
                 const std::string& game_name,
                 const std::string& game_id,
                 const NsoDecompressResult& layout,
                 const Analysis& a,
                 std::string& out_error);

// Draft list in TrophyNX's format (title_id, name, reader, save_files, achievements[] with "count" rules on
// the ids found), marked "_generated" / "_draft": "maybe" like TrophyNX's own drafts. Review it, then copy
// it to sdmc:/switch/TrophyNX/games/.
bool writeTrophyDraft(const std::string& path,
                      const std::string& title_id_hex,
                      const std::string& game_name,
                      const Analysis& a,
                      std::string& out_error);

// Helpers, exposed for the tests.
bool looksLikeAchievementId(const std::string& s);
bool achievementWord(const std::string& lower_text);      // achiev / achiv / acheiv / troph (lower case)
bool isAchievementEnumName(const std::string& type_name);   // TrophyId, EAchievementType, AchievementID...
bool isSentinelMember(const std::string& member);           // None, Max, Count, Invalid...
bool looksLikeSaveHint(const std::string& s);
bool looksLikeKey(const std::string& s);
std::string prettyAchievementName(const std::string& id);
const RefAchievement* referenceFor(const Analysis& a, const std::string& found);   // null when unmatched
std::string slugify(const std::string& s);

} // namespace analyzer
