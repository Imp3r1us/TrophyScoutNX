#pragma once

// Achievement discovery, explained: one record per function a hook finder looked at, and one outcome per external
// achievement. Shared by the console app (log) and the PC batch report (docs/BATCH.md).
//
// The finders (hook.cpp) decide what to hook. This module does not decide anything again: it reads their result
// (targets, and the "  candidate", "  left out", "  kept" log lines that hook::summarize already relies on), adds what
// main's code says about each function (hook::codeFacts: callers, emptied body, callers that test the result), and
// ranks them with explicit evidence. Every point of a score is a line of evidence a person can check; a name alone
// never makes a candidate better than "low". Nothing here says an achievement works: that needs a console test.
//
// External lists (PC, PS4/PS5, Xbox, GOG/Epic, manual): each entry gets one of five outcomes against the Switch build,
// from what reflist matched and where its text was seen. An external list is never proof that an achievement exists
// or can be earned on Switch.
// Portable (no libnx).
#include "analyzer.h"
#include "hook.h"
#include "json.h"
#include "types.h"

#include <string>
#include <vector>

namespace discovery {

// What a function does with an achievement, from its name and the finder's words.
enum class Role {
    Unlock,       // reports / unlocks / awards one achievement
    Progress,     // updates a counter or progress value
    Query,        // asks whether one is unlocked (IsUnlocked, GetAchievement)
    Reset,        // resets, clears, initializes or loads achievement state
    Restore,      // resends achievements already earned (SyncAchievementUnlockState)
    Ui,           // shows a notification, popup or menu
    EventProxy,   // a gameplay event (BossDefeated) that could stand in when no unlock survives
    Unknown,
};
const char* roleName(Role r);
// From the method name alone (one piece of evidence, never decisive). reason: the words that decided it.
Role classify(const std::string& method, std::string& reason);

// How main's code reaches the function.
enum class CodeState {
    Called,          // b / bl to it
    CalledStub,      // still called, but its body is empty: the platform layer was stubbed on this port
    PointerOnly,     // no direct call; pointers to it (vtable, method table, delegate)
    Uncalled,        // nothing reaches it on Switch
    Stripped,        // no code on Switch (metadata names it, main has nothing)
    Inaccessible,    // code exists but the hook can't use it (PC-relative first instruction, shared, abstract)
    Unknown,         // not looked at (no address)
};
const char* stateName(CodeState s);

struct Evidence {
    int weight = 0;      // + supports the candidate, - weakens it
    std::string what;
};

struct FunctionCandidate {
    std::string function;      // as the finder named it ("Ns.Class.Method(param)")
    std::string owner;         // its class / scope, when the name has one
    u64 address = 0;           // main offset, 0 = unknown
    std::string id_source;     // how the achievement id reaches it ("enum in w1", "string in x1", "object field +0x20"...)
    Role role = Role::Unknown;
    std::string role_reason;
    CodeState state = CodeState::Unknown;
    bool has_facts = false;
    hook::CodeFacts facts;
    bool selected = false;     // the finder hooked it
    std::string finder_note;   // the finder's own words (why left out / kept)
    std::string hook_type;     // proposed hook ("bit by number", "bit by name hash"...), empty = none
    std::string hook_reason;
    std::vector<Evidence> evidence;
    std::vector<std::string> risks;
    int score = 0;
    std::string confidence;    // high / medium / low / none: static evidence only, never an in-game result
    std::string next_action;
};

inline constexpr size_t kMaxCandidates = 400;

// From a finished finder result. Hooked functions first, then candidates, then the ones left out.
std::vector<FunctionCandidate> fromResult(const hook::Result& r);
// Attaches code facts (by address) and sets each candidate's state from them.
void addFacts(std::vector<FunctionCandidate>& c, const std::vector<hook::CodeFacts>& facts);
// Scores, ranks (best first) and writes each candidate's confidence and next action. matched: how many of the hook's
// achievements an external list names by id (0 when there is no list or no hook).
void rank(std::vector<FunctionCandidate>& c, const hook::Result& r, size_t matched);
json::Value toJson(const std::vector<FunctionCandidate>& c, size_t max = 100);
std::vector<std::string> toLines(const std::vector<FunctionCandidate>& c, size_t max = 12);

// ---- external achievements against the Switch build --------------------------------------------------------------

struct Mapping {
    std::string id, name;          // the external entry
    std::string outcome;           // see kOutcomes
    std::string internal;          // the Switch-side identifier it maps to, if any
    std::string how;               // reflist's match kind ("id", "name", "guess", "number", "text")
    std::string reason;            // why this outcome, in words
    size_t sightings = 0;          // strings in main / game files naming its id, name or description
    std::vector<std::string> alternatives;   // other Switch identifiers that fit as well (ambiguous)
};
// confirmed_identifier: the same id (separators and ACH_ / TROPHY_ prefixes aside) is in the Switch build.
// inferred_strong:      a different identifier that spells its name, sits next to its text in the game's files, or
//                       has the same number in a numbered list; or words that agree plus its text seen in the game.
// ambiguous:            only word similarity, or several identifiers fit, or its text is seen with no identifier.
// no_evidence:          nothing in the build names it, and the build has no complete set to compare with.
// likely_absent:        the build has a complete achievement set (an enum, or most of the list matched) and this
//                       entry is neither in it nor mentioned anywhere.
extern const char* const kOutcomes[5];
std::vector<Mapping> mapReference(const Analysis& a);
json::Value mappingJson(const std::vector<Mapping>& m);

} // namespace discovery
