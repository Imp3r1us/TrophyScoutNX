// Writes the hook code TrophyScout generates for tests/report_emu.py (SUPERHOT's addresses; the caves after the
// routine's kReportSize, as hook::make places them):
//   rep.bin      the direct-report routine (no status words)       rep_st.bin   with status words at STATUS (0.16.7 latch)
//   cave.bin     enum value in w1                                   ev.bin       event bit 13
//   mid.bin      a cave inside a function (value in w19, moving a nop; x8-x17 and the flags kept)
//   str16.bin    System.String* in x0 (UTF-16 at +0x14)             strobj.bin   an object in x1, its id string at +0x18
//   strtrue.bin  System.String* in x1, only when w2 (a bool) is true
//   cstr.bin     a C string in x0                                   resync.bin   the resync trigger's cave (calls RESYNC)
//   gmyyc.bin    GameMaker YYC script (argc w3, RValue** x4)        gmvm.bin     VM script entry (CScript* x0, argc w1, RValue* x2)
//   gmvmbig.bin  the same for script number 5000                    gmvmpage.bin gmvm.bin's cave at 0x266BFE0 (page end)
// The string caves look names up in a table of hashes: ACH_A, ACH_B, Ünï (stringHash / bytesHash).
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
    const u64 report = 0x266A4D0, cave = 0x266A5D0, counter = 0x3CA3480, back = 0x364624;
    const u64 status = 0x3CA34C0, state = 0x3CA3500, resync = 0x1000000;
    const u32 moved = 0xD10083FF;   // sub sp, sp, #0x20
    const char* names[] = {"ACH_A", "ACH_B", "\xC3\x9Cn\xC3\xAF"};
    std::vector<u32> utf16, bytes;
    for (const char* n : names) utf16.push_back(hook::stringHash(n)), bytes.push_back(hook::bytesHash(n));
    // GameMaker VM: scripts through the GOT slot 0x3D03000 -> object, array at +8; script 5 (and 5000: the
    // register-index load).
    hook::GmVmCall vm, vm_big;
    vm.got = vm_big.got = 0x3D03000;
    vm.array_off = vm_big.array_off = 8;
    vm.index = 5;
    vm_big.index = 5000;
    // String caves: counter, last hash at counter + 4, bits at counter + 8.
    return dump(d + "/rep.bin", hook::reportCode(report, "A5700DCF22A5234A")) &&
                   dump(d + "/rep_st.bin", hook::reportCode(report, "A5700DCF22A5234A", status)) &&
                   dump(d + "/cave.bin", hook::caveCode(cave, counter, counter + 4, 1, 40, moved, back, report)) &&
                   dump(d + "/ev.bin", hook::eventCaveCode(cave, counter, counter + 4, 13, moved, back, report)) &&
                   dump(d + "/mid.bin", hook::midCaveCode(cave, counter, counter + 4, 19, 40, 0xD503201Fu, back, report)) &&
                   dump(d + "/str16.bin", hook::stringCaveCode(cave, counter, counter + 8, 0, utf16, moved, back, -1, -1, report)) &&
                   dump(d + "/strobj.bin", hook::stringCaveCode(cave, counter, counter + 8, 1, utf16, moved, back, 0x18, -1, report)) &&
                   dump(d + "/strtrue.bin", hook::stringCaveCode(cave, counter, counter + 8, 1, utf16, moved, back, -1, 2, report)) &&
                   dump(d + "/cstr.bin", hook::cstrCaveCode(cave, counter, counter + 8, 0, false, bytes, moved, back, report)) &&
                   dump(d + "/resync.bin", hook::resyncCave(cave, state, resync, {0xAA1F03E0u}, moved, back)) &&
                   dump(d + "/gmyyc.bin", hook::gmStringCaveCode(cave, counter, counter + 8, bytes, moved, back, report)) &&
                   dump(d + "/gmvm.bin", hook::gmStringCaveCode(cave, counter, counter + 8, bytes, moved, back, report, &vm)) &&
                   dump(d + "/gmvmbig.bin", hook::gmStringCaveCode(cave, counter, counter + 8, bytes, moved, back, report, &vm_big)) &&
                   dump(d + "/gmvmpage.bin", hook::gmStringCaveCode(0x266BFE0, counter, counter + 8, bytes, moved, back, report, &vm))
               ? 0
               : 1;
}
