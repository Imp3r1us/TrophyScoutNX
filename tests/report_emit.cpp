// Writes the direct-report routine and two caves that call it (SUPERHOT's layout) for tests/report_emu.py.
//   report_emit <dir>  ->  <dir>/rep.bin, cave.bin (enum value in w1), ev.bin (event bit 13), mid.bin (a cave inside a
//   function, value in w19, moving a nop)
#include "hook.h"

#include <cstdio>
#include <string>

static bool dump(const std::string& f, const std::vector<u32>& c) {
    FILE* p = std::fopen(f.c_str(), "wb");
    if (!p) return false;
    const bool ok = std::fwrite(c.data(), 4, c.size(), p) == c.size();
    return std::fclose(p) == 0 && ok;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string d = argv[1];
    const u64 report = 0x266A4D0, cave = 0x266A590, counter = 0x3CA3480, back = 0x364624;
    const u32 moved = 0xD10083FF;   // sub sp, sp, #0x20
    return dump(d + "/rep.bin", hook::reportCode(report, "A5700DCF22A5234A")) &&
                   dump(d + "/cave.bin", hook::caveCode(cave, counter, counter + 4, 1, 40, moved, back, report)) &&
                   dump(d + "/ev.bin", hook::eventCaveCode(cave, counter, counter + 4, 13, moved, back, report)) &&
                   dump(d + "/mid.bin", hook::midCaveCode(cave, counter, counter + 4, 19, 40, 0xD503201Fu, back, report))
               ? 0
               : 1;
}
