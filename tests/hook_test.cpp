// Unlock hook pieces: the cave code (checked against objdump's reading of the Cocoon patch), PC-relative
// detection and the TrophyNX list it writes.
#include "hook.h"

#include <algorithm>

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

    // String ids (Blasphemous' GrantAchievement): words as objdump decoded them.
    HCHECK(hook::stringHash("AC01") == 0x6288F712u);
    HCHECK(hook::stringHash("\xC3\xA9") == ((0x811C9DC5u ^ 0xE9u) * 0x01000193u));   // U+00E9 is one UTF-16 unit
    const std::vector<u32> sc = hook::stringCaveCode(0x31CC830, 0x5450D60, 0x5450D68, 1, {0x6288F712u, 0x6188F57Fu},
                                                     0xAA1F03E1, 0x261C24);
    const std::vector<u32> want_s = {0x90011429, 0x91358129, 0xB940012A, 0x1100054A, 0xB900012A, 0xB40003E1, 0xB940102A,
                                     0x9100502B, 0x5293B8AC, 0x72B0238C, 0x5280326D, 0x72A0200D, 0x340000CA, 0x7840256E,
                                     0x4A0E018C, 0x1B0D7D8C, 0x5100054A, 0x17FFFFFB, 0xB900052C, 0x1000026B, 0x5280000A,
                                     0x7100095F, 0x540001C2, 0xB86A596E, 0x6B0C01DF, 0x54000060, 0x1100054A, 0x17FFFFFA,
                                     0x53037D4D, 0x8B0D0129, 0x3940212E, 0x1200094F, 0x5280002D, 0x1ACF21AD, 0x2A0D01CE,
                                     0x3900212E, 0xAA1F03E1, 0x174254D8, 0x6288F712, 0x6188F57F};
    HCHECK(sc.size() == want_s.size());
    for (size_t i = 0; i < sc.size() && i < want_s.size(); ++i) {
        if (sc[i] != want_s[i]) std::printf("  string cave word %zu: %08X, want %08X\n", i, sc[i], want_s[i]);
        HCHECK(sc[i] == want_s[i]);
    }

    // hook.txt round trip (the console's running-game check reads it).
    {
        hook::Result r;
        r.build_id_full = "5D8B61D234DCE809AABB";
        r.counter = 0x2B0A000;
        r.bits = 0x2B0A004;
        hook::Target t;
        t.method = "Geometric.Platform.PlatformManager.TriggerAchievementUnlock(achievementType)";
        t.address = 0x1A37EF0;
        t.cave = 0x2AE9170;
        r.hooks.push_back(t);
        r.achievements.push_back(hook::Achievement{"Moon_Cloak4", 3, "Moon Cloak 4", "", false});
        r.achievements.push_back(hook::Achievement{"Game_Completed", 17, "", "", false});
        hook::Info info;
        std::string why;
        HCHECK(hook::parseInfo(hook::infoText(r), info, why));
        HCHECK(info.build == r.build_id_full && info.counter == r.counter && info.bits == r.bits && !info.by_name);
        HCHECK(info.hooks.size() == 1 && info.hooks[0].first == 0x1A37EF0 &&
               info.hooks[0].second == (0x14000000u | ((0x2AE9170u - 0x1A37EF0u) / 4)));
        HCHECK(info.methods.size() == 1 && info.methods[0] == t.method);
        HCHECK(info.achievements.size() == 2 && info.achievements[0].value == 3 && info.achievements[0].name == "Moon_Cloak4" &&
               info.achievements[0].display == "Moon Cloak 4" && info.achievements[1].display.empty());
        HCHECK(info.report == 0);
        r.log.push_back("direct report: routine at 0x266A4D0 (TrophyNX's tnx:hook port; the bits stay)");
        HCHECK(hook::hasReport(r) && hook::parseInfo(hook::infoText(r), info, why) && info.report == 1);
        HCHECK(hook::parseInfo("build AA\ncounter 0x10\nbits 0x14\nhook 0x8 0x14000002 M\n", info, why) && info.report == -1);
        HCHECK(!hook::parseInfo("# nothing\n", info, why));
    }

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
    HCHECK(list.find("\"target\": \"0x80\", \"builds\": { \"5D8B61D234DCE809\": \"main+4790A74\" }") != std::string::npos);
    HCHECK(list.find("\"target\": \"0x20\", \"builds\": { \"5D8B61D234DCE809\": \"main+4790A75\" }") != std::string::npos);
    HCHECK(list.find("\"name\": \"Loophole Maneuvers\",\n      \"desc\": \"Released a Moon Ancestor\",\n      \"points\": 10,\n      \"hidden\": true,") != std::string::npos);
    HCHECK(list.find("\"name\": \"Game Completed\"") != std::string::npos);
    HCHECK(list.find("\"created_list\": true") != std::string::npos);

    // By name with a PC list: only the list's achievements reach TrophyNX, once each; a second name for one goes in
    // "_hook_alt_rules"; names that matched nothing stay out (their bit stays in the patch).
    {
        hook::Result n = r;
        n.by_name = true;
        n.achievements = {{"complete_sunlight", 1, "Power Restored", "Complete Sunlight.", false},
                          {"Hb.Runtime.Xbl.XblAchievement.op_Implicit", 30, "", "", false},
                          {"SteamAchievement.CompleteSunlight", 119, "Power Restored", "Complete Sunlight.", false}};
        std::string out, why;
        hook::MergeStats st;
        HCHECK(hook::mergeList("", n, "01004CA01B77E000", "Heavenly Bodies", out, st, why));
        HCHECK(st.added == 1 && st.left_out == 1 && st.alt == 1);
        HCHECK(out.find("Implicit") == std::string::npos);
        HCHECK(out.find("\"_hook_alt_rules\"") != std::string::npos && out.find("SteamAchievement.CompleteSunlight") != std::string::npos);
        HCHECK(out.find("\"target\": \"0x2\"") != std::string::npos);   // the rule: complete_sunlight's bit 1
        // Into a list that has the achievement: its rule stays, the hook's beside it, the second name an alt.
        const std::string have = "{ \"achievements\": [ { \"id\": \"complete_sunlight\", \"name\": \"Power Restored\" } ] }";
        HCHECK(hook::mergeList(have, n, "01004CA01B77E000", "Heavenly Bodies", out, st, why));
        HCHECK(st.filled == 1 && st.added == 0 && st.alt == 1 && st.left_out == 1);
        std::string back;
        bool remove_file = false;
        HCHECK(hook::unmergeList(out, back, remove_file, why) && back.find("_hook") == std::string::npos);
        // Nothing matched: every name stays (no list to go by).
        for (auto& a : n.achievements) a.display.clear();
        HCHECK(hook::mergeList("", n, "01004CA01B77E000", "Heavenly Bodies", out, st, why) && st.added == 3 && st.left_out == 0);
    }

    // probe_ lines of an events file stay out of TrophyNX's list.
    r.achievements.push_back({"probe_ACH_CAT", 20, "", "", false});
    HCHECK(hook::trophyList(r, "01002E700C366000", "COCOON").find("probe") == std::string::npos);
    r.achievements.pop_back();

    // Merging into a hand-made list: its save rules and fields stay, a matching achievement keeps its rule (the
    // hook's beside it), one without a rule takes the hook's, the rest are added; unmerging gives the list back.
    {
        const std::string hand =
            "{\n  \"title_id\": \"01002E700C366000\",\n  \"name\": \"COCOON\",\n  \"reader\": \"es3\",\n"
            "  \"achievements\": [\n"
            "    { \"id\": \"loophole\", \"name\": \"Loophole Maneuvers!\", \"points\": 25, \"rule\": { \"type\": \"flag\", \"path\": \"moon/1\", \"target\": 1.5e1 } },\n"
            "    { \"id\": \"game_completed\", \"name\": \"Done\", \"points\": 50 },\n"
            "    { \"id\": \"hours\", \"name\": \"Ten hours\", \"rule\": { \"type\": \"playtime_hours\", \"target\": 10 } }\n"
            "  ],\n  \"x\": [1, 2, \"\\u00e9\\n\"]\n}\n";
        std::string merged, why;
        hook::MergeStats st;
        HCHECK(hook::mergeList(hand, r, "01002E700C366000", "COCOON", merged, st, why));
        HCHECK(st.kept == 3 && st.beside == 1 && st.filled == 1 && st.added == 0);
        HCHECK(merged.find("\"path\": \"moon/1\", \"target\": 1.5e1 }") != std::string::npos);   // number text kept
        HCHECK(merged.find("\"_hook_rule\": { \"type\": \"memory\"") != std::string::npos);
        HCHECK(merged.find("\"reader\": \"es3\"") != std::string::npos);
        HCHECK(merged.find("\"created_list\": false") != std::string::npos);
        // Installing again replaces the hook's part instead of adding it twice.
        std::string again;
        HCHECK(hook::mergeList(merged, r, "01002E700C366000", "COCOON", again, st, why));
        HCHECK(again == merged);
        std::string back;
        bool remove_file = true;
        HCHECK(hook::unmergeList(merged, back, remove_file, why));
        HCHECK(!remove_file);
        HCHECK(back.find("_hook_rule") == std::string::npos && back.find("trophyscout") == std::string::npos);
        HCHECK(back.find("\"id\": \"game_completed\", \"name\": \"Done\", \"points\": 50 }") != std::string::npos);
        HCHECK(back.find("\"x\": [1, 2, \"\xC3\xA9\\n\"]") != std::string::npos);
        // A list made by the hook alone goes away.
        HCHECK(hook::unmergeList(list, back, remove_file, why) && remove_file);
        // Not JSON: refused, the file stays as it is.
        HCHECK(!hook::mergeList("{ \"achievements\": [ }", r, "01002E700C366000", "COCOON", merged, st, why));
    }

    // GameMaker event cave (Katana ZERO, checked with objdump): bit 0 and bit 14 of the array after the counter.
    {
        const std::vector<u32> c0 = hook::eventCaveCode(0x146560, 0x25F64D0, 0x25F64D4, 0, 0xD103C3FF, 0x7EFE04);
        const std::vector<u32> want0 = {0x90012589, 0x91134129, 0xB940012A, 0x1100054A, 0xB900012A,
                                        0x3940112B, 0x3200016B, 0x3900112B, 0xD103C3FF, 0x141AA620};
        HCHECK(c0 == want0);
        const std::vector<u32> c14 = hook::eventCaveCode(0x146560, 0x25F64D0, 0x25F64D4, 14, 0xD103C3FF, 0x7EFE04);
        HCHECK(c14[5] == 0x3940152B);   // ldrb w11, [x9, #5]
        HCHECK(c14[6] == 0x321A016B);   // orr  w11, w11, #0x40
        HCHECK(c14[7] == 0x3900152B);   // strb w11, [x9, #5]
    }
    // Direct report to TrophyNX's port (SUPERHOT layout, words checked with objdump).
    {
        const std::vector<u32> rep = hook::reportCode(0x266A4D0, "A5700DCF22A5234A");
        HCHECK(rep.size() * 4 == hook::kReportSize);
        // The kernel zeroes x8-x17 on return from every svc: offset, mask, session and the game's x8 are on the stack.
        HCHECK(rep[0] == 0xA9BD07E0u && rep[1] == 0xA90137E8u);                              // stp x0, x1, [sp, #-48]!; stp x8, x13
        HCHECK(rep[2] == 0xD0FECCAAu && rep[3] == 0xCB0A012Fu && rep[4] == 0xF90013EFu);   // adrp x10, main; sub x15; str x15
        HCHECK(rep[5] == 0x10000461u && rep[6] == 0xD40003E1u && rep[7] == 0x35000380u);   // adr x1, name; svc 0x1F; cbnz w0, out
        HCHECK(rep[8] == 0xF90017E1u);                                                       // str x1: the session
        HCHECK(rep[27] == 0xB94023EBu && rep[29] == 0xB9401BEBu);                            // offset, mask from the stack
        HCHECK(rep[31] == 0xF94017E0u && rep[32] == 0xD4000421u);                            // ldr x0, session; svc 0x21
        HCHECK(rep[33] == 0xF94017E0u && rep[34] == 0xD40002C1u);                            // ldr x0, session; svc 0x16
        HCHECK(rep[35] == 0xF9400BE8u && rep[36] == 0xA8C307E0u && rep[37] == 0xD65F03C0u);  // out: ldr x8; ldp x0, x1; ret
        HCHECK(std::count(rep.begin(), rep.end(), 0xD4000421u) == 1);                        // svc 0x21 SendSyncRequest
        HCHECK(std::count(rep.begin(), rep.end(), 0xD40002C1u) == 1);                        // svc 0x16 CloseHandle
        HCHECK(rep[40] == 0x3A786E74u && rep[41] == 0x6B6F6F68u && rep[42] == 0);            // "tnx:hook"
        HCHECK(rep[43] == 0x48584E54u && rep[44] == 0xCF0D70A5u && rep[45] == 0x4A23A522u);  // 'TNXH', build id
        HCHECK(hook::reportCode(0x266A4D0, "").empty());
        // With status words (0.16.5): attempts counted first, each svc's result stored right after it.
        const std::vector<u32> st = hook::reportCode(0x266A4D0, "A5700DCF22A5234A", 0x3CA3490);
        HCHECK(st.size() * 4 == hook::kReportSize);
        HCHECK(st[2] == 0xB000B1CBu && st[3] == 0xB944916Cu && st[4] == 0x1100058Cu && st[5] == 0xB904916Cu);
        const auto svc1f = std::find(st.begin(), st.end(), 0xD40003E1u), svc21 = std::find(st.begin(), st.end(), 0xD4000421u);
        HCHECK(svc1f != st.end() && svc1f[1] == 0xB000B1CBu && svc1f[2] == 0xB9049560u);   // adrp x11; str w0, [x11, #0x494]
        HCHECK(svc21 != st.end() && svc21[1] == 0xB000B1CBu && svc21[2] == 0xB9049960u);   // str w0, [x11, #0x498]
        // Plain cave + tst before the orr + 5 after the strb; the bounds check skips them all.
        const std::vector<u32> plain = hook::caveCode(0x266A590, 0x3CA3480, 0x3CA3484, 1, 40, 0xD10083FF, 0x364624);
        const std::vector<u32> rc = hook::caveCode(0x266A590, 0x3CA3480, 0x3CA3484, 1, 40, 0xD10083FF, 0x364624, 0x266A4D0);
        HCHECK(rc.size() == plain.size() + 6);
        HCHECK(rc[6] == 0x540001E2u);                                                        // b.hs past the report
        HCHECK(rc[13] == 0x6A0D017Fu && rc[16] == 0x540000A1u && rc[17] == 0x91001129u);     // tst; b.ne; add x9, #4
        HCHECK(rc[18] == 0xA9BF7BFDu && rc[19] == 0x97FFFFBDu && rc[20] == 0xA8C17BFDu);     // stp; bl report; ldp
        // Event cave: the mask is a constant (mov w13) and the byte offset is the bit's.
        const std::vector<u32> ev = hook::eventCaveCode(0x266A590, 0x3CA3480, 0x3CA3484, 13, 0xD10083FF, 0x364624, 0x266A4D0);
        HCHECK(ev[6] == 0x721B017Fu && ev[9] == 0x540000C1u && ev[10] == 0x91001529u && ev[11] == 0x5280040Du);
        HCHECK(ev[13] == 0x97FFFFC3u);
        // Without a report address every cave is the plain one.
        HCHECK(hook::eventCaveCode(0x146560, 0x25F64D0, 0x25F64D4, 0, 0xD103C3FF, 0x7EFE04, 0).size() == 10);
    }
    // Native names: the first parameter of a mangled function.
    {
        hook::NativeName n;
        HCHECK(hook::demangleFirst("_ZN12Achievements16AwardAchievementEm", n) && n.nested && n.scope == "Achievements" &&
               n.name == "AwardAchievement" && n.kind == 'i');
        HCHECK(hook::demangleFirst("_Z17UnlockAchievementPKc", n) && !n.nested && n.name == "UnlockAchievement" && n.kind == 's');
        HCHECK(hook::demangleFirst("_ZNK4Game3Ach6UnlockENS_6AchIdE", n) && n.scope == "Game::Ach" && n.kind == 'e');
        HCHECK(hook::demangleFirst("_ZN3Foo6UnlockEPKDs", n) && n.kind == 'w');
        HCHECK(hook::demangleFirst("_ZN3Foo6UnlockEv", n) && n.kind == 0);
        HCHECK(!hook::demangleFirst("_ZN3FooC2Ev", n));   // constructors: not handled
        HCHECK(!hook::demangleFirst("main", n));
    }
    // Moved first instructions (fake game: adrp x2 at 0x280 -> page 0x5C000, moved to a cave at 0x37608). The
    // sequences were checked with aarch64-none-elf-objdump at their addresses.
    {
        auto moved = [](u32 i, u64 from, u64 cave) {
            std::vector<u32> c;
            hook::appendMoved(c, cave, i, from, from + 4);
            return c;
        };
        auto bTarget = [](u32 w, u64 at) { return at + static_cast<u64>(static_cast<s64>(static_cast<s32>(w << 6) >> 6) * 4); };
        std::vector<u32> c = moved(0x900002E2u, 0x280, 0x37608);
        HCHECK(c.size() == 2 && (c[0] & 0x9F00001Fu) == 0x90000002u);
        const u32 imm = ((c[0] >> 29) & 3) | (((c[0] >> 5) & 0x7FFFF) << 2);
        HCHECK(0x37000 + static_cast<u64>(imm) * 4096 == 0x5C000);
        HCHECK(bTarget(c[1], 0x3760C) == 0x284);
        c = moved(0xD10103FFu, 0x280, 0x37608);                      // not PC-relative: unchanged
        HCHECK(c.size() == 2 && c[0] == 0xD10103FFu);
        c = moved(0xB40000C2u, 0x1000, 0x9000);                      // cbz x2, 0x1018 (THEATRHYTHM's TrophyAdapter.Unlock)
        HCHECK(c.size() == 3 && c[0] == 0xB4000042u && bTarget(c[1], 0x9004) == 0x1004 && bTarget(c[2], 0x9008) == 0x1018);
        c = moved(0x36280061u, 0x1000, 0x9000);                      // tbz w1, #5, 0x100C
        HCHECK(c.size() == 3 && c[0] == 0x36280041u && bTarget(c[2], 0x9008) == 0x100C);
        c = moved(0x94000010u, 0x1000, 0x9000);                      // bl 0x1040, then back
        HCHECK(c.size() == 2 && (c[0] >> 26) == 0x25 && bTarget(c[0], 0x9000) == 0x1040 && bTarget(c[1], 0x9004) == 0x1004);
        c = moved(0x14000010u, 0x1000, 0x9000);                      // b 0x1040: a tail call, nothing after
        HCHECK(c.size() == 1 && bTarget(c[0], 0x9000) == 0x1040);
        c = moved(0x58000081u, 0x1000, 0x9000);                      // ldr x1, 0x1010
        HCHECK(c.size() == 4 && c[0] == 0x90FFFFC1u && c[1] == 0x91004021u && c[2] == 0xF9400021u);
        c = moved(0x10000081u, 0x2000, 0x9000);                      // adr x1, 0x2010
        HCHECK(c.size() == 3 && (c[0] & 0x9F00001Fu) == 0x90000001u && c[1] == 0x91004021u);
        HCHECK(hook::movable(0x900002E2u) && hook::movable(0xD65F03C0u) && hook::movable(0x94000010u) &&
               hook::movable(0xB40000C2u) && hook::movable(0x58000081u) && !hook::movable(0x5C000080u));   // ldr d0 (literal)
    }
    // Unreal name cave (Poppy Playtime: WriteAchievementProgress at 0x9472CC, pool blocks at 0x675FD78; checked
    // with objdump): the name pool lookup, the progress check, the table after the code.
    {
        const std::vector<u32> table = {hook::ueNameHash("ACH_Escape"), hook::ueNameHash("Achievement_2")};
        HCHECK(table[0] == hook::stringHash("ach_escape"));
        const std::vector<u32> c =
            hook::ueNameCaveCode(0x409A230, 0x7BA56B0, 0x7BA56B8, 0x675FD78, 2, true, table, 0xFC1B0FE8u, 0x9472D0);
        const std::vector<u32> head = {0xF001D849, 0x911AC129, 0xB940012A, 0x1100054A, 0xB900012A, 0x52A8590E, 0x1E2701D0,
                                       0x1E302000, 0x5400086B, 0xB001362B, 0x9135E16B, 0x53107C4A, 0x1200314A, 0xF86A796B, 0xB40007AB,
                                       0x12003C4A, 0x8B0A056B, 0x7840256A};
        for (size_t i = 0; i < head.size(); ++i) HCHECK(c[i] == head[i]);
        HCHECK(c.size() == 80 && c[c.size() - 5] == 0xFC1B0FE8u && c[c.size() - 4] == 0x1722B3DCu && c[c.size() - 3] == 0xD503201Fu);
        HCHECK(c[c.size() - 2] == table[0] && c.back() == table[1]);
    }
    // GameMaker by-name cave (Katana ZERO 1.0.5, trigger_steam_achievement, checked with objdump).
    {
        const std::vector<u32> table = {hook::bytesHash("ACH_BEAT_DRAGON"), hook::bytesHash("ACH_BEAT_GAME")};
        HCHECK(table[0] == 0x9FEE377Au && table[1] == 0x55A50C8Bu);
        const std::vector<u32> c = hook::gmStringCaveCode(0x17B65A0, 0x27A9F70, 0x27A9F78, table, 0xD10103FF, 0x561614);
        const std::vector<u32> head = {0xF0007F89, 0x913DC129, 0xB940012A, 0x1100054A, 0xB900012A, 0x34000003, 0xF940008B,
                                       0xB400000B, 0xB9400D6A, 0x12005D4A, 0x7100055F, 0x54000001, 0xF940016B};
        for (size_t i = 0; i < head.size(); ++i) {
            if (i == 5 || i == 7 || i == 11) HCHECK((c[i] & 0xFF00001Fu) == head[i]);   // branches to done
            else HCHECK(c[i] == head[i]);
        }
        HCHECK(c[c.size() - 2] == table[0] && c.back() == table[1]);
    }
    // Recording cave (Katana ZERO, first of 2000: counter byte main+0x25F64D0, entry 0x531E60).
    {
        const std::vector<u32> c = hook::recordCaveCode(0x146560, 0x25F64D0, 0xD104C3FF, 0x531E64);
        const std::vector<u32> want = {0x90012589, 0x3953412A, 0x1100054A, 0x3913412A, 0xD104C3FF, 0x140FAE3C};
        HCHECK(c == want);
        hook::Result rr;
        rr.ok = rr.record = true;
        rr.build_id_full = "95242479FF9760B27C62E8D9FD4FDC8F";
        rr.counter = rr.bits = 0x25F64D0;
        hook::Target t;
        t.method = "gml_Object_obj_cat_Other_24";
        t.address = 0xF469B0;
        t.cave = 0x146578;
        rr.hooks.push_back(t);
        hook::Info info;
        std::string why;
        HCHECK(hook::parseInfo(hook::infoText(rr), info, why) && info.record && info.hooks.size() == 1 &&
               info.methods[0] == "gml_Object_obj_cat_Other_24" && info.bits == 0x25F64D0);
    }
    {
        std::vector<hook::EventSpec> ev;
        std::string why;
        HCHECK(hook::parseEvents("# comment\n\nACH_CAT | gml_Object_obj_cat_Other_24 | petting\r\nprobe_X|gml_Script_a\n", ev, why));
        HCHECK(ev.size() == 2 && ev[0].id == "ACH_CAT" && ev[0].function == "gml_Object_obj_cat_Other_24" &&
               ev[0].note == "petting" && ev[1].id == "probe_X" && ev[1].function == "gml_Script_a" && ev[1].note.empty());
        HCHECK(!hook::parseEvents("ACH_CAT gml_Object_obj_cat_Other_24\n", ev, why));
        HCHECK(!hook::parseEvents("# nothing\n", ev, why));
    }

    {   // Name rules (judged on the corpus table, tests/corpus.sh): each case is a mistake seen in a real game.
        HCHECK(hook::eventScore("OnBossDefeated") > 0 && hook::eventScore("HandleChallengeSuccess") > 0);
        HCHECK(hook::eventScore("Achievement_Completed") > hook::eventScore("FinishDialog"));   // strong over weak
        HCHECK(hook::eventScore("OnMontageBlendingOut") == 0);    // "ending" inside Blending
        HCHECK(hook::eventScore("BPF_CancelPendingActions") == 0);   // "ending" inside Pending
        HCHECK(hook::eventScore("ActivateQuestionView") == 0);    // "quest" inside Question
        HCHECK(hook::eventScore("BPF_IsProgressionRewardUnlocked") == 0 && hook::eventScore("GetReward") == 0);
        HCHECK(hook::eventScore("Quests_Completed") > 0 && hook::eventScore("BossKilled") > 0);
        HCHECK(hook::libraryScope("FMOD::Output") && hook::libraryScope("OT::Ligature") && hook::libraryScope("CAkLEngine") &&
               !hook::libraryScope("ChallengeManager"));
        HCHECK(hook::queryName("IsAchievementUnlocked") && hook::queryName("hasTrophy") && !hook::queryName("UnlockAchievement") &&
               !hook::queryName("island"));
        HCHECK(hook::spareWord("CheatManager.LogPlayerFields") && hook::spareWord("DebugDrawCross") && hook::spareWord("RunTests"));
        HCHECK(!hook::spareWord("TouchScreenTextEditorEventHandler") && !hook::spareWord("LatestSave") &&
               !hook::spareWord("Contest"));
        HCHECK(hook::unsafeToEmpty("CheckFlagAcquired") && hook::unsafeToEmpty(".cctor") && hook::unsafeToEmpty("OnRenderImage") &&
               hook::unsafeToEmpty("Internal_GetNodeDataFromManaged") && hook::unsafeToEmpty("ToString") &&
               !hook::unsafeToEmpty("LogPlayerFields"));
        {   // An achievement object: its id string from the field (x16), a length cap, the usual name lookup.
            const std::vector<u32> c = hook::stringCaveCode(0x1000, 0x10000, 0x10008, 1, {1, 2}, 0xD503201Fu, 0x2004, 32);
            const std::vector<u32> plain = hook::stringCaveCode(0x1000, 0x10000, 0x10008, 1, {1, 2}, 0xD503201Fu, 0x2004);
            HCHECK(std::find(c.begin(), c.end(), 0xF9401030u) != c.end());     // ldr x16, [x1, #32]
            HCHECK(std::find(c.begin(), c.end(), 0x7104015Fu) != c.end());     // cmp w10, #256
            HCHECK(std::find(plain.begin(), plain.end(), 0xF9401030u) == plain.end() && c.size() == plain.size() + 4);
        }
        HCHECK(hook::resyncName("SyncAchievementUnlockState") && hook::resyncName("RetryAllAchievements") &&
               hook::resyncName("RestoreTrophies") && hook::resyncName("VerifyAndSetMissedAchievements"));
        HCHECK(!hook::resyncName("ResetAchievements") && !hook::resyncName("DebugSyncAchievements") &&
               !hook::resyncName("UnlockAchievement") && !hook::resyncName("CacheAchievements") &&
               !hook::resyncName("SyncSettings"));
    }

    std::printf(g_fail ? "hook: %d FAILURE(S)\n" : "hook: all checks passed\n", g_fail);
    return g_fail;
}
