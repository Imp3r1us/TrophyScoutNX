#pragma once

// Memory value search (in the style of EdiZon / Breeze) that ends in TrophyNX "memory" rules, for games with no
// unlock hook and an unreadable save: their counters (gallery items bought, missions done, matches won) are in RAM.
//
//   1. a first search: a known value (the gallery count on screen) or "unknown" (a snapshot of the memory);
//   2. refinements after each return to the game: equal to a new value, changed, unchanged, increased, decreased,
//      increased by N;
//   3. a candidate becomes a rule: main+offset as it is; a heap address through a pointer path from main
//      ("[[main+X]+Y]+Z", which TrophyNX's memory rules read), found by a pointer search and checked again after a
//      game restart;
//   4. the rule goes into switch/TrophyNX/games/<TID>.json for one achievement of the game's list (the list's
//      other achievements and rules stay; the list as it was is kept as <TID>.json.bak).
//
// TrophyScout runs from the album over the game, so it closes each time the player goes back to the game: the
// search lives on the SD card (switch/TrophyScout/memsearch/<TID>/), streamed in 1 MB pieces, so it fits in applet
// mode's memory. Candidates file: 12-byte records (address u64, value u32), by address. Snapshot file: the
// regions' bytes one after another.
//
// Portable (no libnx): the game's memory comes through a Reader; the tests use a fake one on a PC.
#include "types.h"

#include <functional>
#include <string>
#include <vector>

namespace memsearch {

enum class Kind : u8 { Main, Heap, Alias, Other };
const char* kindName(Kind k);

// A readable and writable range of the game's memory.
struct Region {
    u64 base = 0, size = 0;
    Kind kind = Kind::Other;
};

// Where main, the heap and the alias region are (dmnt:cht's metadata).
struct Bases {
    u64 main = 0, main_size = 0, heap = 0, heap_size = 0, alias = 0, alias_size = 0;
    Kind kindOf(u64 addr) const;
    // "main+1A2B", "heap+3C4D0", "alias+10"; an address outside them: "0x...".
    std::string text(u64 addr) const;
};

using Reader = std::function<bool(u64 addr, void* out, size_t size)>;
using Progress = std::function<void(double done_01)>;

// 1, 2 or 4 bytes: the counters are unsigned.
bool validWidth(int w);
const char* widthName(int w);   // "u8", "u16", "u32"
u32 maxValue(int w);

enum class Op : u8 { Equal, Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy };
const char* opName(Op op);
// Does a value that was `old` and is now `cur` stay a candidate? arg: Equal / IncreasedBy / DecreasedBy's number.
bool keep(Op op, u32 old, u32 cur, u32 arg, int width);

struct Cand {
    u64 addr = 0;
    u32 value = 0;   // the value at the last step
};

// The search as saved on the SD card (state.txt beside the data files).
struct State {
    std::string tid, build;   // title id, the main's build id (16 hex digits, as TrophyNX's "builds" keys)
    u64 pid = 0;              // the game process: another one (the game restarted) has moved its heap
    int width = 4;
    int scope = 3;            // 1 main, 2 heap, 3 both
    u32 step = 0;             // 0: nothing searched yet
    bool snapshot = false;    // the data is a snapshot (unknown first search), not candidates
    u64 count = 0;            // candidates (snapshot: positions)
    Bases bases;
    std::vector<Region> regions;
    std::vector<std::string> history;   // one line per step
};
std::string writeState(const State& s);
bool parseState(const std::string& text, State& s);

// The regions to search for a scope (1 main, 2 heap, 3 both).
std::vector<Region> inScope(const std::vector<Region>& all, int scope);

// More candidates than this: the search stops and asks for a more precise one (a wider type, a value that isn't
// 0 or 1, main only). 16M records = 192 MB on the SD card.
constexpr u64 kMaxCandidates = 16u * 1024 * 1024;
// A snapshot bigger than this can't be one file on a FAT32 card.
constexpr u64 kMaxSnapshot = 0xFFF00000ull;

// First search for a known value: the candidates file at out_path. False (why) on a read/write error or too many.
bool searchKnown(const std::vector<Region>& regions, const Reader& read, int width, u32 value, const std::string& out_path,
                 u64& count, std::string& why, const Progress& progress = Progress());
// First search for an unknown value: the regions' bytes to out_path (count = positions).
bool snapshot(const std::vector<Region>& regions, const Reader& read, int width, const std::string& out_path, u64& count,
              std::string& why, const Progress& progress = Progress());
// The next step: from the snapshot or the candidates at in_path to the candidates at out_path.
bool refine(const State& s, const std::string& in_path, const Reader& read, Op op, u32 arg, const std::string& out_path,
            u64& count, std::string& why, const Progress& progress = Progress());

// Up to n candidates from position first of a candidates file.
std::vector<Cand> readCands(const std::string& path, u64 first, size_t n);
bool readValue(const Reader& read, u64 addr, int width, u32& out);

// ---- Pointer paths: main+X holds a pointer, +Y holds the next one, ... the last one +Z is the value.
struct Chain {
    std::vector<s64> offsets;   // offsets[0]: from main's base; then, after each pointer read, the offset added
    std::string text() const;   // TrophyNX's syntax: "[[main+X]+Y]+Z"
};
bool parseChain(const std::string& text, Chain& out);
// Follows a chain in the running game (any pointer unreadable or 0: false).
bool resolve(const Chain& c, const Bases& b, const Reader& read, u64& out);

struct PointerOptions {
    int depth = 2;               // pointers to follow, 1..4
    u64 max_offset = 0x1000;     // largest offset after a pointer (a field's place in its object)
    size_t max_nodes = 40000;    // heap pointers kept per level
    size_t max_results = 300;
};
// Searches main (and, for the levels in between, the heap) for pointers that lead to target. Shortest paths and
// smallest offsets first. capped: a level had more pointers than max_nodes (some paths may be missing).
std::vector<Chain> pointerSearch(const std::vector<Region>& regions, const Bases& b, const Reader& read, u64 target,
                                 const PointerOptions& opt, bool& capped, const Progress& progress = Progress());

// ---- TrophyNX rules
struct Achievement {
    std::string id, name, desc;
    bool hidden = false;
    std::string from;   // "TrophyNX list", "Steam list"...
};
// What a rule can be for: the TrophyNX list's achievements (tnx_json: its text, may be empty), then the reference
// list's (switch/TrophyScout/lists/<TID>.txt) that the TrophyNX list doesn't have yet.
std::vector<Achievement> achievementsFor(const std::string& tnx_json, const std::string& reflist_text);
// The first number in a description ("Purchase 100 gallery items" -> 100, "1,000" -> 1000); 1 when none.
u32 targetFromText(const std::string& text);

struct RuleSpec {
    std::string address;   // "main+1A2B", "[[main+X]+Y]+Z", "heap+..."
    int width = 4;
    std::string cmp = ">=";
    u32 target = 1;
    u32 max = 0;           // 0: none
    std::string build;     // TrophyNX's "builds" key: the first 16 hex digits of main's build id
};
inline constexpr const char* kMemsearchSource = "trophyscout-memsearch";
// Adds the rule for achievement a to a TrophyNX list (existing empty: a new list). The list's other achievements
// and rules stay. A new achievement gets "_source": "trophyscout-memsearch". One the list has: the same rule made
// here earlier for another build keeps its builds and gains this one; any other rule is replaced and kept beside
// it ("_rule_before_memsearch"; an unlock hook's as "_hook_rule", so uninstalling the hook leaves this rule).
// what: a sentence for the screen.
bool addRule(const std::string& existing, const std::string& tid, const std::string& game, const Achievement& a,
             const RuleSpec& r, std::string& out, std::string& what, std::string& why);
// On the SD card (root "sdmc:"): <root>/switch/TrophyNX/games/<TID>.json, the list as it was copied to .json.bak.
bool writeRule(const std::string& root, const std::string& tid, const std::string& game, const Achievement& a,
               const RuleSpec& r, std::string& what, std::string& why);

} // namespace memsearch
