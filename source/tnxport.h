#pragma once

// Is TrophyNX's live module (sys-trophynx 0.32.0+, TrophyNX 0.37.0+) listening on its "tnx:hook" port? A hook's
// direct report goes there; without it the hook's bits are still read through the memory rules.
#include <string>
#include <switch.h>

namespace tnxport {

enum class State { Listening, Missing, Unknown };

// Connects to the port and closes the session at once (the module drops a session that sends nothing).
// rc: the kernel's answer, for Unknown.
State probe(Result* rc = nullptr);

// One line for the screens: "Live module: ..." (has_report: this hook's patch carries the direct report).
std::string line(State s, Result rc, bool has_report);

} // namespace tnxport
