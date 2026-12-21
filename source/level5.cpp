#include "level5.h"

#include <cstdlib>
#include <cstring>
#include <map>

namespace level5 {

namespace {

// Ni no Kuni: Wrath of the White Witch: tools/level5_trophy_rules.py on the PS3 version's (BLES01555)
// trophy_config.cfg.bin with the Switch main. Trophy numbers are the PSN ones (0 = the Platinum, unlocked by
// TrophyNX's list itself).
const char kNiNoKuni[] = R"(# Ni no Kuni: Wrath of the White Witch (PS3 trophy_config.cfg.bin)
1 = GetGlobalBitFlag(#D1C378B0) == 0 && GetGlobalBitFlag(#EAD86D53) == 1
2 = GetGlobalBitFlag(#48CA290A) == 0 && GetGlobalBitFlag(#BD59A480) == 1
3 = GetGlobalBitFlag(#3FCD199C) == 0 && GetGlobalBitFlag(#81634063) == 1
4 = GetGlobalBitFlag(#A1A98C3F) == 0 && GetGlobalBitFlag(#983DE3BA) == 1
5 = GetGlobalBitFlag(#D6AEBCA9) == 0 && GetGlobalBitFlag(#94BDF9A7) == 1
6 = GetGlobalBitFlag(#4FA7ED13) == 0 && GetGlobalBitFlag(#47E09E6D) == 1
7 = GetGlobalBitFlag(#38A0DD85) == 0 && GetGlobalBitFlag(#7E494B1C) == 1
8 = GetGlobalBitFlag(#A81FC014) == 0 && GetGlobalBitFlag(#C8874E62) == 1
9 = GetMoney() >= 500000
10 = GetGlobalIntFlag(#99D921EB) >= 50
11 = GetGlobalIntFlag(#450E1CD5) >= 2000
12 = GetGlobalIntFlag(#D4871908) >= 1000
13 = GetGlobalBitFlag(#EE132FD2) == 1
14 = GetGlobalBitFlag(#E72735A6) == 1
15 = GetGlobalIntFlag(#EDD1253C) >= 10
16 = GetCaptureImagenSpeciesNum() >= 20
17 = GetCaptureImagenSpeciesNum() >= 250
18 = GetQuestClearNum(1) >= 15
19 = GetQuestClearNum(1) >= 60
20 = GetQuestClearNum(2) >= 10
21 = GetQuestClearNum(2) >= 40
22 = IsCompleteHeroLicence()
23 = GetCombinedRecipeNum() >= 10
24 = GetCombinedRecipeNum() >= 120
25 = GetGlobalIntFlag(#52AFD57D) >= 100
26 = GetMapVisitedRatio() >= 99
27 = GetGlobalBitFlag(#5F7AAE33) == 1
28 = GetInventoryNumCategoryType(10, 4) >= GetItemConfigNumCategoryType(10, 4)
29 = GetGlobalShortFlag(#207912C6) > 0
30 = GetGlobalShortFlag(#D4ADA797) > 0
31 = GetMainCharaSkillLearnRatio(#E8F5B5D9) >= 100
32 = GetMainCharaSkillLearnRatio(#FC8BD8DC) >= 100
33 = GetMainCharaSkillLearnRatio(#4437BFB9) >= 100
)";

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

bool identChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

// "Func(1, #ABCD)" from s[i]; i past it.
bool parseCall(const std::string& s, size_t& i, Call& out, std::string& why) {
    while (i < s.size() && s[i] == ' ') ++i;
    const size_t b = i;
    while (i < s.size() && identChar(s[i])) ++i;
    out.func = s.substr(b, i - b);
    if (out.func.empty() || i >= s.size() || s[i] != '(') {
        why = "expected a function call at \"" + s.substr(b) + "\"";
        return false;
    }
    ++i;
    out.args.clear();
    while (true) {
        while (i < s.size() && s[i] == ' ') ++i;
        if (i < s.size() && s[i] == ')') {
            ++i;
            return true;
        }
        if (!out.args.empty()) {
            if (i >= s.size() || s[i] != ',') {
                why = "expected , or ) in " + out.func;
                return false;
            }
            ++i;
            while (i < s.size() && s[i] == ' ') ++i;
        }
        const bool hash = i < s.size() && s[i] == '#';
        if (hash) ++i;
        char* end = nullptr;
        const long long v = hash ? static_cast<long long>(std::strtoull(s.c_str() + i, &end, 16))
                                 : std::strtoll(s.c_str() + i, &end, 10);
        if (!end || end == s.c_str() + i) {
            why = "bad argument in " + out.func;
            return false;
        }
        i = static_cast<size_t>(end - s.c_str());
        out.args.push_back(static_cast<u32>(v));
    }
}

bool parseTerm(const std::string& text, Term& t, std::string& why) {
    const std::string s = trim(text);
    size_t i = 0;
    if (!parseCall(s, i, t.lhs, why)) return false;
    while (i < s.size() && s[i] == ' ') ++i;
    if (i == s.size()) {   // a bare call: true when not 0
        t.op = Ne;
        t.rhs = 0;
        return true;
    }
    static const std::pair<const char*, Op> ops[] = {{">=", Ge}, {"<=", Le}, {"==", Eq}, {"!=", Ne}, {">", Gt}, {"<", Lt}};
    bool found = false;
    for (const auto& o : ops) {
        if (s.compare(i, std::strlen(o.first), o.first) == 0) {
            t.op = o.second;
            i += std::strlen(o.first);
            found = true;
            break;
        }
    }
    if (!found) {
        why = "expected an operator at \"" + s.substr(i) + "\"";
        return false;
    }
    while (i < s.size() && s[i] == ' ') ++i;
    if (i < s.size() && (identChar(s[i]) && !(s[i] >= '0' && s[i] <= '9'))) {
        t.rhs_call = true;
        if (!parseCall(s, i, t.rhs_c, why)) return false;
    } else {
        char* end = nullptr;
        const long long v = std::strtoll(s.c_str() + i, &end, 10);
        if (!end || end == s.c_str() + i) {
            why = "expected a number at \"" + s.substr(i) + "\"";
            return false;
        }
        t.rhs = static_cast<u32>(static_cast<s32>(v));
        i = static_cast<size_t>(end - s.c_str());
    }
    while (i < s.size() && s[i] == ' ') ++i;
    if (i != s.size()) {
        why = "unexpected \"" + s.substr(i) + "\"";
        return false;
    }
    return true;
}

// A tiny A32 assembler: words, labels, b/bl/ldr-literal fixups.
struct Asm {
    u64 base;
    std::vector<u32> w;
    std::map<std::string, size_t> labels;
    struct Fix {
        size_t at;
        std::string label;
        int kind;   // 0 branch (cond/link in the word), 1 ldr literal
    };
    std::vector<Fix> fixes;
    explicit Asm(u64 b) : base(b) {}
    u64 here() const { return base + w.size() * 4; }
    void put(u32 x) { w.push_back(x); }
    void label(const std::string& l) { labels[l] = w.size(); }
    void branch(u32 cond_link, const std::string& l) {   // cond_link: 0xEA000000 b, 0xEB000000 bl, 0x0A000000 beq...
        fixes.push_back({w.size(), l, 0});
        put(cond_link);
    }
    void ldrLit(u32 rt, const std::string& l, u32 cond = 0xE) {
        fixes.push_back({w.size(), l, 1});
        put((cond << 28) | 0x051F0000u | (rt << 12));
    }
    bool finish(std::string& why) {
        for (const auto& f : fixes) {
            const auto it = labels.find(f.label);
            if (it == labels.end()) {
                why = "assembler: no label " + f.label;
                return false;
            }
            const s64 delta = static_cast<s64>(it->second * 4) - static_cast<s64>(f.at * 4 + 8);
            if (f.kind == 0) {
                w[f.at] |= static_cast<u32>(delta / 4) & 0xFFFFFFu;
            } else {
                const u64 mag = static_cast<u64>(delta < 0 ? -delta : delta);
                if (mag > 4095) {
                    why = "assembler: literal out of reach";
                    return false;
                }
                w[f.at] = (w[f.at] & ~0x00800FFFu) | (delta >= 0 ? 0x00800000u : 0) | static_cast<u32>(mag);
            }
        }
        return true;
    }
};

enum : u32 { AND = 0, SUB = 2, ADD = 4, TST = 8, CMP = 10, ORR = 12, MOV = 13 };
enum : u32 { EQ = 0x0, NE = 0x1, LO = 0x3, GE = 0xA, LT = 0xB, GT = 0xC, LE = 0xD, AL = 0xE };

u32 dpImm(u32 op, u32 rd, u32 rn, u32 imm8, u32 cond = AL) {
    const u32 s = (op == TST || op == CMP) ? 1u : 0u;
    return (cond << 28) | 0x02000000u | (op << 21) | (s << 20) | (rn << 16) | (rd << 12) | (imm8 & 0xFF);
}
u32 dpReg(u32 op, u32 rd, u32 rn, u32 rm, u32 cond = AL) {
    const u32 s = (op == TST || op == CMP) ? 1u : 0u;
    return (cond << 28) | (op << 21) | (s << 20) | (rn << 16) | (rd << 12) | rm;
}
u32 ldrImm(u32 rt, u32 rn, u32 off, u32 cond = AL) { return (cond << 28) | 0x05900000u | (rn << 16) | (rt << 12) | off; }
u32 strImm(u32 rt, u32 rn, u32 off, u32 cond = AL) { return (cond << 28) | 0x05800000u | (rn << 16) | (rt << 12) | off; }
u32 ldrbImm(u32 rt, u32 rn, u32 off) { return 0xE5D00000u | (rn << 16) | (rt << 12) | off; }
u32 strbImm(u32 rt, u32 rn, u32 off) { return 0xE5C00000u | (rn << 16) | (rt << 12) | off; }
u32 ldrbReg(u32 rt, u32 rn, u32 rm) { return 0xE7D00000u | (rn << 16) | (rt << 12) | rm; }
u32 strbReg(u32 rt, u32 rn, u32 rm) { return 0xE7C00000u | (rn << 16) | (rt << 12) | rm; }
// ldrh / ldrsb / ldrsh rt, [rn, #off] (off < 256)
u32 ldrMiscK(u32 bits4, u32 rt, u32 rn, u32 off, u32 cond) {   // bits4: 0xB ldrh, 0xD ldrsb, 0xF ldrsh
    return (cond << 28) | 0x01D00000u | (rn << 16) | (rt << 12) | ((off >> 4) << 8) | (bits4 << 4) | (off & 15);
}
u32 lsrImm(u32 rd, u32 rm, u32 n) { return 0xE1A00020u | (rd << 12) | (n << 7) | rm; }
u32 lslReg(u32 rd, u32 rm, u32 rs) { return 0xE1A00010u | (rd << 12) | (rs << 8) | rm; }
u32 push(u32 list) { return 0xE92D0000u | list; }
u32 pop(u32 list) { return 0xE8BD0000u | list; }
u32 blxReg(u32 rm) { return 0xE12FFF30u | rm; }

} // namespace

u32 nameHash(const std::string& s) {
    u32 c = 0xFFFFFFFFu;
    for (unsigned char ch : s) {
        c ^= ch;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return c;   // no final xor
}

bool parseRules(const std::string& text, std::vector<Rule>& out, std::string& why) {
    out.clear();
    size_t b = 0;
    int line_no = 0;
    while (b <= text.size()) {
        size_t e = text.find('\n', b);
        if (e == std::string::npos) e = text.size();
        const std::string line = trim(text.substr(b, e - b));
        b = e + 1;
        ++line_no;
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) {
            why = "line " + std::to_string(line_no) + ": expected \"<trophy> = <condition>\"";
            return false;
        }
        Rule r;
        char* end = nullptr;
        const std::string head = trim(line.substr(0, eq));
        r.trophy = static_cast<int>(std::strtol(head.c_str(), &end, 10));
        if (!end || *end || head.empty()) {
            why = "line " + std::to_string(line_no) + ": bad trophy number";
            return false;
        }
        std::string rest = line.substr(eq + 1);
        size_t at = 0;
        while (true) {
            const size_t amp = rest.find("&&", at);
            Term t;
            if (!parseTerm(rest.substr(at, amp == std::string::npos ? std::string::npos : amp - at), t, why)) {
                why = "line " + std::to_string(line_no) + ": " + why;
                return false;
            }
            r.terms.push_back(t);
            if (amp == std::string::npos) break;
            at = amp + 2;
        }
        out.push_back(r);
    }
    if (out.empty()) {
        why = "no rules";
        return false;
    }
    return true;
}

std::string builtinRules(const std::string& tid) {
    std::string t = tid;
    for (auto& c : t) {
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 32);
    }
    if (t == "0100E5600D446000") return kNiNoKuni;
    return "";
}

u32 armB(u64 from, u64 to) {
    return 0xEA000000u | (static_cast<u32>((static_cast<s64>(to) - static_cast<s64>(from) - 8) / 4) & 0xFFFFFFu);
}
bool armIsB(u32 w) { return (w & 0xFF000000u) == 0xEA000000u; }
u64 armBTarget(u32 w, u64 from) {
    s64 off = static_cast<s64>(w & 0xFFFFFFu);
    if (off & 0x800000) off -= 1 << 24;
    return static_cast<u64>(static_cast<s64>(from) + 8 + off * 4);
}
bool armPcRelative(u32 w) {
    if ((w >> 28) == 0xF) return true;                                   // unconditional space (blx imm...)
    if ((w & 0x0E000000u) == 0x0A000000u) return true;                   // b / bl
    if ((w & 0x0E000000u) == 0x08000000u) return (w & 0x8000u) != 0 || ((w >> 16) & 15) == 15;   // ldm/stm with pc
    if (((w >> 16) & 15) == 15 || ((w >> 12) & 15) == 15) return true;   // rn or rd is pc
    if ((w & 0x0E000000u) == 0 && (w & 15) == 15) return true;           // rm is pc
    return false;
}

Cave caveCode(u64 cave, u64 counter, u64 bits, u64 state, const Table& table, const std::vector<Entry>& entries) {
    Cave out;
    Asm a(cave);
    // Per entry: push {r12, lr}; mov r12, #<function index, 0xFF: none>; bl check; pop {r12, lr}; <first>; b entry + 4.
    for (size_t i = 0; i < entries.size(); ++i) {
        out.stubs.push_back(a.here());
        a.put(push((1u << 12) | (1u << 14)));
        a.put(dpImm(MOV, 12, 0, entries[i].function < 32 ? entries[i].function : 0xFF));
        a.branch(0xEB000000u, "check");
        a.put(pop((1u << 12) | (1u << 14)));
        a.put(entries[i].first);
        a.put(armB(a.here(), entries[i].address + 4));
    }
    // check. r4 main's runtime base, r5 term, r6 terms left, r7 AND of the rule's terms so far, r8 left value,
    // r9 bits, r11 state {busy, last tick}.
    a.label("check");
    a.put(push(0x5FFF));                       // push {r0-r12, lr}: with the stub's 8 bytes, sp stays 8-aligned
    a.ldrLit(4, "base");
    const u64 at_sub = a.here();
    a.put(dpReg(SUB, 4, 15, 4));               // sub r4, pc, r4  (literal = this instruction's offset + 8)
    a.ldrLit(0, "counter");
    a.put(dpReg(ADD, 0, 0, 4));
    a.put(ldrImm(1, 0, 0));
    a.put(dpImm(ADD, 1, 1, 1));
    a.put(strImm(1, 0, 0));
    a.ldrLit(11, "state");
    a.put(dpReg(ADD, 11, 11, 4));
    a.put(ldrImm(0, 11, 0));
    a.put(dpImm(CMP, 0, 0, 0));
    a.branch(0x1A000000u, "out");              // bne out: a check under way (its own calls land here)
    // The game itself called function r12: its state is ready, the check may call it from now on (seen, state + 8).
    a.put(dpImm(CMP, 0, 12, 32));
    a.put(dpImm(MOV, 0, 0, 1, LO));
    a.put((LO << 28) | 0x01A00C10u);           // movlo r0, r0, lsl r12
    a.put(ldrImm(1, 11, 8, LO));
    a.put(dpReg(ORR, 1, 1, 0, LO));
    a.put(strImm(1, 11, 8, LO));
    a.put(0xEC510F0Eu);                        // mrrc p15, 0, r0, r1, c14: CNTPCT
    a.put(ldrImm(1, 11, 4));
    a.put(dpReg(SUB, 1, 0, 1));
    a.ldrLit(2, "gate");
    a.put(dpReg(CMP, 0, 1, 2));
    a.branch(0x3A000000u, "out");              // bcc out: the last check began less than the gate ago
    a.put(strImm(0, 11, 4));
    a.put(dpImm(MOV, 0, 0, 1));
    a.put(strImm(0, 11, 0));
    a.put(dpImm(SUB, 13, 13, 32));             // res, arg0, arg1 Values and argv
    a.ldrLit(9, "bits");
    a.put(dpReg(ADD, 9, 9, 4));
    a.ldrLit(5, "table");
    a.put(dpReg(ADD, 5, 5, 4));
    a.ldrLit(6, "count");
    a.put(dpImm(MOV, 7, 0, 1));
    a.label("loop");
    a.put(dpImm(CMP, 0, 6, 0));
    a.branch(0x0A000000u, "done");
    // A term whose functions the game hasn't called yet is false for now (not called: its state may not exist).
    a.put(ldrImm(3, 11, 8));                   // seen
    a.put(ldrbImm(1, 5, 0));
    a.put(dpImm(AND, 1, 1, 31));
    a.put(0xE1A00133u);                        // mov r0, r3, lsr r1
    a.put(dpImm(TST, 0, 0, 1));
    a.branch(0x0A000000u, "unsafe");
    a.put(ldrbImm(0, 5, 1));
    a.put(dpImm(TST, 0, 0, 0x20));
    a.branch(0x0A000000u, "safe");             // no right-hand function
    a.put(ldrImm(1, 5, 8));
    a.put(0xE1A00133u);                        // mov r0, r3, lsr r1
    a.put(dpImm(TST, 0, 0, 1));
    a.branch(0x0A000000u, "unsafe");
    a.label("safe");
    a.put(ldrbImm(1, 5, 0));
    a.put(dpImm(AND, 1, 1, 31));
    a.branch(0xEB000000u, "calli");
    a.put(dpReg(MOV, 8, 0, 0));                // mov r8, r0
    a.put(ldrbImm(1, 5, 1));
    a.put(dpImm(TST, 0, 1, 0x20));
    a.put(ldrImm(0, 5, 8, EQ));                // ldreq r0, [r5, #8]: the constant
    a.branch(0x0A000000u, "compare");
    a.put(ldrImm(1, 5, 8));
    a.branch(0xEB000000u, "calli");            // the right-hand call
    a.label("compare");
    // r2 = 1 (lt), 2 (eq) or 4 (gt); the op's accepted outcomes are 3 bits of the masks literal.
    a.put(dpReg(CMP, 0, 8, 0));
    a.put(dpImm(MOV, 2, 0, 1, LT));
    a.put(dpImm(MOV, 2, 0, 2, EQ));
    a.put(dpImm(MOV, 2, 0, 4, GT));
    a.put(ldrbImm(1, 5, 1));
    a.put(dpImm(AND, 1, 1, 7));
    a.put(dpReg(ADD, 1, 1, 1) | (1u << 7));    // add r1, r1, r1, lsl #1: op * 3
    a.ldrLit(3, "masks");
    a.put(0xE1A03133u);                        // mov r3, r3, lsr r1
    a.put(dpReg(TST, 0, 3, 2));
    a.put(dpImm(MOV, 2, 0, 1, NE));
    a.put(dpImm(MOV, 2, 0, 0, EQ));
    a.branch(0xEA000000u, "opdone");
    a.label("unsafe");
    a.put(dpImm(MOV, 2, 0, 0));
    a.label("opdone");
    a.put(dpReg(AND, 7, 7, 2));
    a.put(ldrbImm(1, 5, 1));
    a.put(dpImm(TST, 0, 1, 0x10));
    a.branch(0x1A000000u, "next");             // ANDed with the next term
    a.put(dpImm(CMP, 0, 7, 0));
    a.branch(0x0A000000u, "reset");
    a.put(ldrbImm(1, 5, 2));                   // the trophy's bit
    a.put(lsrImm(2, 1, 3));
    a.put(dpImm(AND, 3, 1, 7));
    a.put(dpImm(MOV, 12, 0, 1));
    a.put(lslReg(12, 12, 3));
    a.put(ldrbReg(3, 9, 2));
    a.put(dpReg(ORR, 3, 3, 12));
    a.put(strbReg(3, 9, 2));
    a.label("reset");
    a.put(dpImm(MOV, 7, 0, 1));
    a.label("next");
    a.put(dpImm(ADD, 5, 5, 12));
    a.put(dpImm(SUB, 6, 6, 1));
    a.branch(0xEA000000u, "loop");
    a.label("done");
    a.put(dpImm(ADD, 13, 13, 32));
    a.put(dpImm(MOV, 0, 0, 0));
    a.put(strImm(0, 11, 0));                   // not busy
    a.label("out");
    a.put(pop(0x9FFF));                        // pop {r0-r12, pc}

    // calli: r1 = function index -> call.
    a.label("calli");
    a.ldrLit(0, "handlers");
    a.put(dpReg(ADD, 0, 0, 4));
    a.put(0xE7900101u);                        // ldr r0, [r0, r1, lsl #2]
    // call: r0 = handler offset; arguments from the term at r5. Returns its value as an int in r0.
    a.label("call");
    a.put(push((1u << 10) | (1u << 14)));      // push {r10, lr}: check's frame is now at sp + 8
    a.put(dpReg(ADD, 10, 0, 4));
    a.put(dpImm(ADD, 1, 13, 8));
    a.put(dpImm(MOV, 2, 0, 5));                // type 5: a 32-bit int (hashes too)
    a.put(strbImm(2, 1, 0));
    a.put(strbImm(2, 1, 8));
    a.put(strbImm(2, 1, 16));
    a.put(ldrImm(2, 5, 4));
    a.put(strImm(2, 1, 12));
    a.put(ldrbImm(2, 5, 3));
    a.put(strImm(2, 1, 20));
    a.put(dpImm(MOV, 2, 0, 0));
    a.put(strImm(2, 1, 4));
    a.put(dpImm(ADD, 2, 1, 8));
    a.put(strImm(2, 1, 24));                   // argv[0] = &arg0
    a.put(dpImm(ADD, 2, 1, 16));
    a.put(strImm(2, 1, 28));                   // argv[1] = &arg1
    a.put(dpReg(MOV, 0, 0, 1));                // r0 = &result
    a.put(ldrbImm(1, 5, 0));
    a.put(lsrImm(1, 1, 6));                    // r1 = argc
    a.put(dpImm(ADD, 2, 0, 24));               // r2 = argv
    a.put(blxReg(10));
    a.put(dpImm(ADD, 1, 13, 8));
    a.put(ldrbImm(2, 1, 0));                   // the result's type
    a.put(dpImm(MOV, 0, 0, 0));
    a.put(dpImm(CMP, 0, 2, 6));
    a.branch(0x0A000000u, "float");
    a.put(dpImm(CMP, 0, 2, 0));
    a.put(ldrMiscK(0xD, 0, 1, 4, EQ));         // ldrsbeq
    a.put(dpImm(CMP, 0, 2, 1));
    a.put(ldrbImm(0, 1, 4) & 0x0FFFFFFFu);     // ldrbeq
    a.put(dpImm(CMP, 0, 2, 2));
    a.put(ldrMiscK(0xF, 0, 1, 4, EQ));         // ldrsheq
    a.put(dpImm(CMP, 0, 2, 3));
    a.put(ldrMiscK(0xB, 0, 1, 4, EQ));         // ldrheq
    a.put(dpImm(CMP, 0, 2, 4));
    a.put(ldrImm(0, 1, 4, EQ));
    a.put(dpImm(CMP, 0, 2, 5));
    a.put(ldrImm(0, 1, 4, EQ));
    a.put(pop((1u << 10) | (1u << 15)));       // pop {r10, pc}
    a.label("float");
    a.put(0xED910A01u);                        // vldr s0, [r1, #4]
    a.put(0xEEBD0AC0u);                        // vcvt.s32.f32 s0, s0
    a.put(0xEE100A10u);                        // vmov r0, s0
    a.put(pop((1u << 10) | (1u << 15)));

    a.label("base");
    a.put(static_cast<u32>(at_sub + 8));
    a.label("counter");
    a.put(static_cast<u32>(counter));
    a.label("state");
    a.put(static_cast<u32>(state));
    a.label("gate");
    a.put(kGateTicks);
    a.label("masks");                          // Gt 100, Ge 110, Eq 010, Ne 101, Lt 001, Le 011 (gt eq lt)
    a.put(4u | 6u << 3 | 2u << 6 | 5u << 9 | 1u << 12 | 3u << 15);
    a.label("bits");
    a.put(static_cast<u32>(bits));
    a.label("count");
    a.put(table.count);
    a.label("handlers");
    a.put(static_cast<u32>(a.here() + 8));     // the handlers' offsets right after the next literal
    a.label("table");
    a.put(static_cast<u32>(a.here() + 4 + table.handlers.size() * 4));
    for (u32 h : table.handlers) a.put(h);
    std::string why;
    if (!a.finish(why)) {
        out.stubs.clear();
        return out;
    }
    for (u32 w : a.w) {
        for (int i = 0; i < 4; ++i) out.bytes.push_back(static_cast<u8>(w >> (8 * i)));
    }
    out.bytes.insert(out.bytes.end(), table.bytes.begin(), table.bytes.end());
    return out;
}

} // namespace level5
