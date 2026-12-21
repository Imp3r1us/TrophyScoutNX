#include "tnxport.h"

#include <cstdio>

namespace tnxport {

State probe(Result* rc_out) {
    Handle h = INVALID_HANDLE;
    const Result rc = svcConnectToNamedPort(&h, "tnx:hook");
    if (rc_out) *rc_out = rc;
    if (R_SUCCEEDED(rc)) {
        svcCloseHandle(h);
        return State::Listening;
    }
    if (R_VALUE(rc) == KERNELRESULT(NotFound)) return State::Missing;   // 0xF201: no such port
    return State::Unknown;   // e.g. all its sessions busy: the port is there, or something unexpected
}

std::string line(State s, Result rc, bool has_report) {
    switch (s) {
        case State::Listening:
            return has_report ? "Live module: TrophyNX is listening (tnx:hook): this hook's unlocks show at once."
                              : "Live module: TrophyNX is listening (tnx:hook), but this patch has no direct report: "
                                "TrophyNX reads the bits instead.";
        case State::Missing:
            return "Live module: TrophyNX's tnx:hook port isn't there (TrophyNX older than 0.37.0, or its live module "
                   "is off): unlocks still come through the bits, every second, with Atmosphere's cheats on. Update "
                   "TrophyNX for instant unlocks.";
        default: {
            char b[300];
            if (R_VALUE(rc) == 0x10601)   // kernel 131 (port closed): the name is registered, nobody serves it
                std::snprintf(b, sizeof(b), "Live module: TrophyNX's tnx:hook port is registered but closed (0x%X): its "
                              "live module started, then stopped. Restart the console or update TrophyNX; unlocks "
                              "still come through the bits, with Atmosphere's cheats on.", rc);
            else if (R_VALUE(rc) == 0xE01 || R_VALUE(rc) == 0x10801)   // kernel 7 (out of sessions), 132 (limit reached)
                std::snprintf(b, sizeof(b), "Live module: no session left to check TrophyNX's tnx:hook port (0x%X): "
                              "it is probably there and busy.", rc);
            else
                std::snprintf(b, sizeof(b), "Live module: couldn't check TrophyNX's tnx:hook port (0x%X).", rc);
            return b;
        }
    }
}

} // namespace tnxport
