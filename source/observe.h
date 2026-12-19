#pragma once

// Controlled observations with a recording hook: the console's running-game check (- in TrophyScout) appends one
// checkpoint per check to hooks/<TID>/observations.txt, labelled by the buttons held with -:
//     -        unlabeled
//     ZL + -   idle:    nothing was done since the last check (the control)
//     ZR + -   action:  one action was done since the last check (the action meant to earn an achievement)
// Checks of one game process (same pid) and build form intervals; each interval's label is the later check's.
// compare() ranks the recorded functions by how they behave across intervals:
//     background                 ran in an idle interval: runs without the action
//     correlated_once            ran in one action interval: a single before / after (never proof of cause)
//     correlated_no_control      ran in action intervals, but no idle interval was recorded to compare with
//     inconsistent               ran in some action intervals only
//     reproducible_correlation   ran in most (>= 2/3, at least 2) action intervals and in no idle one
// Nothing here confirms an unlock function: that takes the achievement unlocking in-game with a hook on it.
//
// Line format (text, one checkpoint per line, oldest first, at most kMaxCheckpoints kept):
//     tso1 <seq> <pid hex> <build id, 16 hex> <label> <counters as hex, 2 digits per function>
// Labels are "unlabeled", "idle", "action" or "action:<achievement id>" (no spaces). Counters are the recording's u8
// run counters (they wrap at 256). Bounded: n functions -> 2n + ~60 bytes a line, 64 lines.
// Portable (no libnx).
#include "json.h"
#include "types.h"

#include <string>
#include <vector>

namespace observe {

inline constexpr size_t kMaxCheckpoints = 64;
inline constexpr size_t kMaxFunctions = 8192;

struct Checkpoint {
    u32 seq = 0;
    u64 pid = 0;
    std::string build;    // 16 hex digits
    std::string label = "unlabeled";
    std::vector<u8> counters;
};

std::string formatLine(const Checkpoint& c);
// Lines that don't parse are skipped and counted in `bad` (a cut-off last line after a power loss).
std::vector<Checkpoint> parse(const std::string& text, size_t* bad = nullptr);
// The file's new text with c appended (seq = last + 1), the oldest dropped past kMaxCheckpoints.
std::string append(const std::string& existing, Checkpoint c);

enum class Verdict { Background, CorrelatedOnce, CorrelatedNoControl, Inconsistent, Reproducible };
const char* verdictName(Verdict v);

struct FunctionStats {
    size_t index = 0;            // hook index (u8 at bits + index)
    std::string name;
    std::string label;           // the action label it is ranked for ("action", "action:ACH_X")
    size_t fired = 0, total = 0;            // action intervals with that label: ran / all
    size_t idle_fired = 0, idle_total = 0;
    size_t other_fired = 0;      // other action labels it ran in (specificity)
    std::vector<int> deltas;     // runs (mod 256) in each action interval it ran in
    bool same_count = false;     // the same number of runs every time
    double score = 0;            // fired/total - idle_fired/idle_total - other actions' share
    Verdict verdict = Verdict::CorrelatedOnce;
    std::string why;
};

struct Comparison {
    size_t checkpoints = 0, intervals = 0, idle = 0, action = 0, unlabeled = 0, skipped = 0;
    std::vector<std::string> labels;         // the action labels seen
    std::vector<FunctionStats> ranked;       // best first, per label; functions that never ran in an action left out
    std::vector<std::string> notes;
};

// names[i]: hook i's function (hook.txt's methods); build: only checkpoints of this build count ("" = any).
Comparison compare(const std::vector<Checkpoint>& cps, const std::vector<std::string>& names, const std::string& build = "");
json::Value toJson(const Comparison& c, size_t max = 50);
std::vector<std::string> toLines(const Comparison& c, size_t max = 15);

} // namespace observe
