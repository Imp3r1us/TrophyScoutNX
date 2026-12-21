#pragma once

// Level-5 engine games (Ni no Kuni: Wrath of the White Witch...): their PlayStation versions check trophies with
// data/rc/system/trophy_config.cfg.bin, one condition per trophy written in the engine's expression language
// ("GetQuestClearNum(1) >= 15"). The Switch ports keep the script command that asks for that check
// (RequestCheckTrophy) and every function the conditions call, but the command is an empty stub and the config is
// gone. The hook puts the check back: at the command's entry, a cave calls the game's own expression functions
// (handler(Value* result, int argc, Value** args)) for each trophy's condition and sets bit <trophy number> when
// it holds. The conditions come from the PlayStation version (tools/level5_trophy_rules.py), as rules built into
// TrophyScout per title; the functions are found by name in main, so a rule set is not tied to one build.
//
// These mains are 32-bit ARM (AArch32): the cave is A32 code. Portable (no libnx).
#include "types.h"

#include <string>
#include <vector>

namespace level5 {

struct Call {
    std::string func;            // "GetQuestClearNum"
    std::vector<u32> args;       // ints, or hashes (#D1C378B0); at most 2
};

enum Op { Gt = 0, Ge = 1, Eq = 2, Ne = 3, Lt = 4, Le = 5 };

struct Term {
    Call lhs;
    Op op = Ne;
    bool rhs_call = false;       // compares with a second call (same arguments), else with rhs
    u32 rhs = 0;
    Call rhs_c;
};

struct Rule {
    int trophy = 0;              // PSN trophy number (the bit)
    std::vector<Term> terms;     // all must hold
};

// One rule per line: "<trophy> = <term> [&& <term>]...", term = "Func(args) <op> <int | Func(args)>" or "Func(args)"
// (true when not 0); args: decimal ints or #hex hashes; ops > >= == != < <=. '#' starts a comment line.
bool parseRules(const std::string& text, std::vector<Rule>& out, std::string& why);
// The rules built into TrophyScout for a title (16 hex digits), "" if none.
std::string builtinRules(const std::string& tid);

// The engine's name hash: CRC-32 without the final xor.
u32 nameHash(const std::string& s);

// The term table the cave walks: 12 bytes per term {u8 function index | argc << 6, u8 op | flags << 4 (1 = AND
// with the next term, 2 = rhs is a call), u8 bit, u8 arg1, u32 arg0, u32 rhs (a constant, or a function index)},
// and the functions' main offsets (handlers, at most 32). handler(name) gives a function's main offset (0 =
// missing: the table is not built, why says which).
struct Table {
    std::vector<u8> bytes;
    std::vector<u32> handlers;
    std::vector<std::string> names;   // handlers' names
    u32 count = 0;
    int max_bit = 0;
};
template <typename HandlerOf>
bool buildTable(const std::vector<Rule>& rules, HandlerOf handler, Table& out, std::string& why);

// Where the cave hooks in: a function's entry and its first instruction (not PC-relative).
struct Entry {
    u64 address = 0;
    u32 first = 0;
    u32 function = 0xFF;   // the entry is this table function (its handler): once the game calls it, the check may
};                         // call it too (before that, rules using it are false: its state may not exist yet)
// The cave (A32) at main offset `cave`. Each entry branches to its stub: bl check, then the entry's first
// instruction and b back. check counts every run (u32 at counter); unless a check is under way (it calls the hooked
// functions itself) it marks the entry's function as seen, and unless the last check began less than ~2 s ago
// (CNTPCT; u32s at state: busy, last tick, seen mask) it tests every rule whose functions were all seen and sets
// their bits (bits + n/8, 1 << n%8). stubs[i] = entry i's stub. Code, literals, the handlers
// and the term table, in that order.
struct Cave {
    std::vector<u8> bytes;
    std::vector<u64> stubs;
};
Cave caveCode(u64 cave, u64 counter, u64 bits, u64 state, const Table& table, const std::vector<Entry>& entries);
constexpr u32 kGateTicks = 19200000u * 2;   // 2 s of the 19.2 MHz system counter

// A32 helpers (exposed for the tests and the patch check).
u32 armB(u64 from, u64 to);                       // b <to>
bool armIsB(u32 w);                               // unconditional b
u64 armBTarget(u32 w, u64 from);
bool armPcRelative(u32 w);                        // reads or writes pc (can't be moved)

} // namespace level5

#include "level5_table.inl"
