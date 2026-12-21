// Level-5 trophy rules (source/level5.*): the rules parser, the engine's name hash, the term table and the A32
// pieces the patch check relies on. The cave itself is run on a real main in an ARM emulator (docs/AI_BRIEF.md).
#include "level5.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#define LCHECK(cond)                                                                \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

int runLevel5Tests() {
    int failures = 0;
    // The engine hashes names with CRC-32 without the final xor (RequestCheckTrophy's entry in Ni no Kuni's table).
    LCHECK(level5::nameHash("RequestCheckTrophy") == 0x0973DF5Bu);

    std::vector<level5::Rule> rules;
    std::string why;
    const std::string text =
        "# comment\n"
        "1 = GetGlobalBitFlag(#D1C378B0) == 0 && GetGlobalBitFlag(#EAD86D53) == 1\r\n"
        "9 = GetMoney() >= 500000\n"
        "22 = IsCompleteHeroLicence()\n"
        "28 = GetInventoryNumCategoryType(10, 4) >= GetItemConfigNumCategoryType(10, 4)\n"
        "40 = GetQuestClearNum(-1) < -5\n";
    LCHECK(level5::parseRules(text, rules, why));
    LCHECK(rules.size() == 5);
    if (rules.size() == 5) {
        LCHECK(rules[0].trophy == 1 && rules[0].terms.size() == 2);
        LCHECK(rules[0].terms[0].lhs.func == "GetGlobalBitFlag" && rules[0].terms[0].lhs.args.size() == 1 &&
               rules[0].terms[0].lhs.args[0] == 0xD1C378B0u && rules[0].terms[0].op == level5::Eq && rules[0].terms[0].rhs == 0);
        LCHECK(rules[0].terms[1].rhs == 1);
        LCHECK(rules[1].terms[0].lhs.args.empty() && rules[1].terms[0].op == level5::Ge && rules[1].terms[0].rhs == 500000);
        LCHECK(rules[2].terms[0].op == level5::Ne && rules[2].terms[0].rhs == 0);   // a bare call: not 0
        LCHECK(rules[3].terms[0].rhs_call && rules[3].terms[0].rhs_c.func == "GetItemConfigNumCategoryType" &&
               rules[3].terms[0].lhs.args.size() == 2 && rules[3].terms[0].lhs.args[1] == 4);
        LCHECK(rules[4].terms[0].op == level5::Lt && rules[4].terms[0].rhs == static_cast<u32>(-5) &&
               rules[4].terms[0].lhs.args[0] == static_cast<u32>(-1));
    }
    LCHECK(!level5::parseRules("1 = GetMoney( >= 5\n", rules, why));
    LCHECK(!level5::parseRules("x = GetMoney() >= 5\n", rules, why));
    LCHECK(!level5::parseRules("1 = GetMoney() => 5\n", rules, why));
    LCHECK(!level5::parseRules("# nothing\n", rules, why));

    // The term table: 12 bytes a term, function indexes into handlers (first use first), AND flag on all but a
    // rule's last term, rhs-call flag, the trophy's bit, arg1 as a byte.
    LCHECK(level5::parseRules(text, rules, why));
    std::map<std::string, u32> h = {{"GetGlobalBitFlag", 0x1000}, {"GetMoney", 0x2000}, {"IsCompleteHeroLicence", 0x3000},
                                    {"GetInventoryNumCategoryType", 0x4000}, {"GetItemConfigNumCategoryType", 0x5000},
                                    {"GetQuestClearNum", 0x6000}};
    auto lookup = [&](const std::string& f) -> u32 { return h.count(f) ? h[f] : 0; };
    level5::Table t;
    LCHECK(level5::buildTable(rules, lookup, t, why));
    LCHECK(t.count == 6 && t.bytes.size() == 72 && t.max_bit == 40 && t.handlers.size() == 6);
    auto rd = [&](size_t at) { u32 v; std::memcpy(&v, &t.bytes[at], 4); return v; };
    if (t.bytes.size() == 72 && t.handlers.size() == 6) {
        LCHECK(t.handlers[0] == 0x1000 && t.names[3] == "GetInventoryNumCategoryType" && t.handlers[4] == 0x5000);
        LCHECK(t.bytes[0] == (0 | 1 << 6) && t.bytes[1] == (level5::Eq | 1 << 4) && t.bytes[2] == 1 && rd(4) == 0xD1C378B0u);
        LCHECK(t.bytes[12] == (0 | 1 << 6) && t.bytes[13] == level5::Eq && rd(20) == 1);   // the rule's last term
        LCHECK(t.bytes[24] == 1 && rd(28) == 0 && rd(32) == 500000);                       // GetMoney(): index 1, argc 0
        LCHECK(t.bytes[48] == (3 | 2 << 6) && t.bytes[49] == (level5::Ge | 2 << 4) && t.bytes[51] == 4 && rd(52) == 10 &&
               rd(56) == 4);                                                               // rhs: function 4
    }
    h.erase("GetMoney");
    LCHECK(!level5::buildTable(rules, lookup, t, why) && why.find("GetMoney") != std::string::npos);
    LCHECK(!level5::parseRules("1 = GetQuestClearNum(1, 300) >= 1\n", rules, why) ||
           !level5::buildTable(rules, lookup, t, why));                                    // a second argument over 255

    // A32: b encodes and decodes, PC-relative instructions are refused, each stub replays and branches back.
    LCHECK(level5::armB(0x8FCA88, 0x1161A50) == 0xEA2193F0u);
    LCHECK(level5::armIsB(0xEA2193F0u) && level5::armBTarget(0xEA2193F0u, 0x8FCA88) == 0x1161A50);
    LCHECK(level5::armBTarget(level5::armB(0x2000, 0x1000), 0x2000) == 0x1000);
    LCHECK(!level5::armPcRelative(0xE92D4C10u));   // push {r4, sl, fp, lr}
    LCHECK(level5::armPcRelative(0xE59F0010u));    // ldr r0, [pc, #16]
    LCHECK(level5::armPcRelative(0xE08F0000u));    // add r0, pc, r0
    LCHECK(level5::armPcRelative(0xEB000010u));    // bl
    h["GetMoney"] = 0x2000;
    LCHECK(level5::parseRules(text, rules, why) && level5::buildTable(rules, lookup, t, why));
    const std::vector<level5::Entry> entries{{0x1000, 0xE92D4FF0u, 0}, {0x8FCA88, 0xE92D4C10u, 0xFF}};
    const level5::Cave cave = level5::caveCode(0x10000, 0x20000, 0x20004, 0x2000C, t, entries);
    LCHECK(cave.stubs.size() == 2 && cave.stubs[0] == 0x10000 && cave.stubs[1] == 0x10018);
    LCHECK(cave.bytes.size() > t.bytes.size() &&
           std::memcmp(&cave.bytes[cave.bytes.size() - t.bytes.size()], t.bytes.data(), t.bytes.size()) == 0);
    for (size_t k = 0; k < cave.stubs.size() && cave.bytes.size() > 40; ++k) {
        u32 w[6];
        std::memcpy(w, &cave.bytes[static_cast<size_t>(cave.stubs[k] - 0x10000)], 24);
        LCHECK(w[0] == 0xE92D5000u && w[1] == (0xE3A0C000u | (k == 0 ? 0u : 0xFFu)) && (w[2] & 0xFF000000u) == 0xEB000000u &&
               w[3] == 0xE8BD5000u && w[4] == entries[k].first && level5::armIsB(w[5]) &&
               level5::armBTarget(w[5], cave.stubs[k] + 20) == entries[k].address + 4);
    }
    LCHECK(!level5::builtinRules("0100e5600d446000").empty() && level5::builtinRules("0100000000010000").empty());
    LCHECK(level5::parseRules(level5::builtinRules("0100E5600D446000"), rules, why) && rules.size() == 33);
    return failures;
}
