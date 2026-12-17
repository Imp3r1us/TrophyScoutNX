// Unlock hook pieces: the cave code (checked against objdump's reading of the Cocoon patch), PC-relative
// detection and the TrophyNX list it writes.
#include "hook.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
#define HCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)
} // namespace

int runHookTests() {
    // Cocoon: cave 0x2AE9170, counter 0x4790A70, bits +4, value in w1, 18 achievements (limit 19),
    // first instruction stp x29, x30, [sp, #-48]!, back to 0x1A37EF4. Words as objdump decoded them.
    const std::vector<u32> want = {0xF000E529, 0x9129C129, 0xB940012A, 0x1100054A, 0xB900012A, 0x71004C3F,
                                   0x54000122, 0x53037C2A, 0x8B0A0129, 0x3940112B, 0x1200082C, 0x5280002D,
                                   0x1ACC21AD, 0x2A0D016B, 0x3900112B, 0xA9BD7BFD, 0x17BD3B51};
    const std::vector<u32> got = hook::caveCode(0x2AE9170, 0x4790A70, 0x4790A74, 1, 19, 0xA9BD7BFD, 0x1A37EF4);
    HCHECK(got == want);
    // static method: value in w0
    const std::vector<u32> st = hook::caveCode(0x2AE9170, 0x4790A70, 0x4790A74, 0, 19, 0xA9BD7BFD, 0x1A37EF4);
    HCHECK(st[5] == 0x71004C1F && st[7] == 0x53037C0A && st[10] == 0x1200080C);

    HCHECK(!hook::pcRelative(0xA9BD7BFD));   // stp x29, x30, [sp, #-48]!
    HCHECK(!hook::pcRelative(0xD10083FF));   // sub sp, sp, #0x20
    HCHECK(hook::pcRelative(0x90000009));    // adrp x9, .
    HCHECK(hook::pcRelative(0x94000000));    // bl .
    HCHECK(hook::pcRelative(0x14000000));    // b .
    HCHECK(hook::pcRelative(0xB4000040));    // cbz x0, .+8
    HCHECK(hook::pcRelative(0x58000040));    // ldr x0, literal
    HCHECK(hook::pcRelative(0xD65F03C0));    // ret

    hook::Result r;
    r.ok = true;
    r.build_id = "5D8B61D234DCE809";
    r.build_id_full = "5D8B61D234DCE8098DE5753181F981EE";
    r.enum_name = "Geometric.Achievements.AchievementType";
    r.counter = 0x4790A70;
    r.bits = 0x4790A74;
    r.achievements = {{"Moon_Cloak1", 7, "Loophole Maneuvers", "Released a Moon Ancestor", true}, {"Game_Completed", 13, "", "", false}};
    const std::string list = hook::trophyList(r, "01002E700C366000", "COCOON");
    HCHECK(list.find("\"target\": \"0x80\", \"builds\": {\"5D8B61D234DCE809\": \"main+4790A74\"}") != std::string::npos);
    HCHECK(list.find("\"target\": \"0x20\", \"builds\": {\"5D8B61D234DCE809\": \"main+4790A75\"}") != std::string::npos);
    HCHECK(list.find("\"name\": \"Loophole Maneuvers\", \"desc\": \"Released a Moon Ancestor\", \"points\": 10, \"hidden\": true,") != std::string::npos);
    HCHECK(list.find("\"name\": \"Game Completed\"") != std::string::npos);

    std::printf(g_fail ? "hook: %d FAILURE(S)\n" : "hook: all checks passed\n", g_fail);
    return g_fail;
}
