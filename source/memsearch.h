#pragma once

// Memory value search (in the style of EdiZon / Breeze) that ends in TrophyNX "memory" rules, for games with no
// unlock hook and an unreadable save: their counters (gallery items bought, missions done, matches won) are in RAM.
//
//   1. a first search: a known value (the gallery count on screen) or "unknown" (a snapshot of the memory);
//   2. refinements after each return to the game: equal / not equal to a value, below / above it, changed,
//      unchanged, increased, decreased, increased / decreased by N, a flag that flipped;
//   3. a candidate becomes a rule: main+offset as it is; a heap address through a pointer path from main
//      ("[[main+X]+Y]+Z", which TrophyNX's memory rules read), found by a pointer search and checked again after a
//      game restart;
//   4. the rule goes into switch/TrophyNX/games/<TID>.json for one achievement of the game's list (the list's
//      other achievements and rules stay; the list as it was is kept as <TID>.json.bak).
//
// TrophyScout runs from the album over the game, so it closes each time the player goes back to the game: the
// search lives on the SD card (switch/TrophyScout/memsearch/<TID>/), streamed in 1 MB pieces, so it fits in applet
// mode's memory. Candidates file: records (address u64, then the value's bytes in 4, or 8 for f64), by address.
// Snapshot file: the regions' bytes one after another.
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

// What a value is, by TrophyNX's "value_type" names. A search reads it at every multiple of its size.
enum class Type : u8 { U8, U16, U32, S32, F32, F64 };
constexpr Type kTypes[] = {Type::U8, Type::U16, Type::U32, Type::S32, Type::F32, Type::F64};
int typeSize(Type t);
const char* typeName(Type t);   // "u8" ... "f64"
bool parseType(const std::string& s, Type& out);
bool isFloat(Type t);
bool isSigned(Type t);          // s32 and the floats
double typeMax(Type t);         // integers: their largest value; floats: the number picker's limit
// A value's bytes (little endian, zero-extended to 64 bits) and the number they hold.
u64 loadRaw(const u8* p, Type t);
double asNumber(u64 raw, Type t);
// "12", "-3", "1.5": for the screen, and a valid JSON number for TrophyNX (NaN and infinities: "0").
std::string numberText(double v, Type t);

// Floats: how far apart two values may be and still count as equal (rounding on screen, float steps).
constexpr double kEpsChoices[] = {0, 0.0001, 0.001, 0.01, 0.1, 0.5, 1};
constexpr double kDefaultEps = 0.01;

enum class Op : u8 { Equal, NotEqual, Less, Greater, Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy,
                     BitFlip };
const char* opName(Op op);
bool opTakesValue(Op op);   // Equal ... Greater, IncreasedBy, DecreasedBy, BitFlip (its mask)
// Does a value that was `old_raw` and is now `cur_raw` (as loadRaw reads them) stay a candidate? arg: the number
// typed, or BitFlip's mask: 0 = was 0 and isn't any more (a flag set), else exactly those bits changed (integers
// only). eps: floats' tolerance for equal / changed / by N; integers compare exactly. A float that isn't a number
// (NaN, infinity) never stays.
bool keep(Op op, Type t, u64 old_raw, u64 cur_raw, double arg, double eps = 0);

struct Cand {
    u64 addr = 0;
    u64 value = 0;   // the value's bytes at the last step (loadRaw)
};

// The search as saved on the SD card (state.txt beside the data files).
struct State {
    std::string tid, build;   // title id, the main's build id (16 hex digits, as TrophyNX's "builds" keys)
    u64 pid = 0;              // the game process: another one (the game restarted) has moved its heap
    Type type = Type::U32;
    double eps = 0;           // floats: the tolerance (kEpsChoices)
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
// 0 or 1, main only). 16M records = 192 MB on the SD card (256 MB for f64).
constexpr u64 kMaxCandidates = 16u * 1024 * 1024;
// A snapshot bigger than this can't be one file on a FAT32 card.
constexpr u64 kMaxSnapshot = 0xFFF00000ull;

// First search for a known value: the candidates file at out_path. False (why) on a read/write error or too many.
// Floats match within eps.
bool searchKnown(const std::vector<Region>& regions, const Reader& read, Type t, double value, double eps,
                 const std::string& out_path, u64& count, std::string& why, const Progress& progress = Progress());
// First search for an unknown value: the regions' bytes to out_path (count = positions).
bool snapshot(const std::vector<Region>& regions, const Reader& read, Type t, const std::string& out_path, u64& count,
              std::string& why, const Progress& progress = Progress());
// The next step: from the snapshot or the candidates at in_path to the candidates at out_path.
bool refine(const State& s, const std::string& in_path, const Reader& read, Op op, double arg, const std::string& out_path,
            u64& count, std::string& why, const Progress& progress = Progress());

// Up to n candidates from position first of a candidates file of type t.
std::vector<Cand> readCands(const std::string& path, Type t, u64 first, size_t n);
bool readValue(const Reader& read, u64 addr, Type t, u64& raw);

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

// A TrophyNX memory rule (its memrules.h): "value_type", "cmp", "target", optional "change" and "max".
struct RuleSpec {
    std::string address;   // "main+1A2B", "[[main+X]+Y]+Z", "heap+..."
    Type type = Type::U32;
    std::string cmp = ">=";   // >=, >, <=, <, ==, != or & (bits: target is the mask, written "0x..")
    double target = 1;
    double max = 0;           // 0: none. Above it the value is garbage (a pointer read during a loading screen)
    std::string change;       // "": as it is; "becomes": only once it was false this session; "increase": target is
                              // how much it rose this session
    std::string build;        // TrophyNX's "builds" key: the first 16 hex digits of main's build id
};
constexpr const char* kCmps[] = {">=", ">", "<=", "<", "==", "!=", "&"};
constexpr const char* kChanges[] = {"", "becomes", "increase"};
// Can TrophyNX use it? Floats take no == / != (TrophyNX compares them exactly) and no &; & needs a mask >= 1.
bool checkRule(const RuleSpec& r, std::string& why);
// A ceiling for a value that may be garbage (may_move: through a pointer or on the heap): 32-bit integers and
// floats get max(9999999, 10 x target); u8 / u16, bit tests and main's own data none (0).
double suggestedMax(Type t, const std::string& cmp, double target, bool may_move);
// "u32 at main+10 >= 100, becomes, max 9999999"
std::string describe(const RuleSpec& r);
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
