// The memory search (source/memsearch.cpp) on a fake game memory: first searches, refinements, pointer paths, and
// the TrophyNX rules it writes.
#include "json.h"
#include "memsearch.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace memsearch;

namespace {
int g_fail = 0;
#define MCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

struct FakeMem {
    std::vector<Region> regions;
    std::vector<std::vector<u8>> bytes;
    void add(u64 base, u64 size, Kind k) {
        regions.push_back(Region{base, size, k});
        bytes.emplace_back(static_cast<size_t>(size), 0);
    }
    u8* at(u64 a) {
        for (size_t i = 0; i < regions.size(); ++i) {
            if (a >= regions[i].base && a < regions[i].base + regions[i].size) return &bytes[i][static_cast<size_t>(a - regions[i].base)];
        }
        return nullptr;
    }
    void put32(u64 a, u32 v) { std::memcpy(at(a), &v, 4); }
    void put16(u64 a, u16 v) { std::memcpy(at(a), &v, 2); }
    void put64(u64 a, u64 v) { std::memcpy(at(a), &v, 8); }
    void put8(u64 a, u8 v) { *at(a) = v; }
    void putF32(u64 a, float v) { std::memcpy(at(a), &v, 4); }
    void putF64(u64 a, double v) { std::memcpy(at(a), &v, 8); }
    Reader reader() {
        return [this](u64 a, void* out, size_t n) {
            for (size_t i = 0; i < regions.size(); ++i) {
                if (a >= regions[i].base && a + n <= regions[i].base + regions[i].size) {
                    std::memcpy(out, &bytes[i][static_cast<size_t>(a - regions[i].base)], n);
                    return true;
                }
            }
            return false;
        };
    }
};

std::string slurp(const std::string& p) {
    std::string s;
    FILE* fp = std::fopen(p.c_str(), "rb");
    if (!fp) return s;
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof(b), fp)) > 0;) s.append(b, n);
    std::fclose(fp);
    return s;
}

u64 rawF32(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}
u64 rawF64(double d) {
    u64 b;
    std::memcpy(&b, &d, 8);
    return b;
}
u64 rawS32(s32 v) { return static_cast<u32>(v); }

const json::Value* findAch(const json::Value& root, const std::string& id) {
    const json::Value* achs = root.get("achievements");
    if (!achs) return nullptr;
    for (const auto& e : achs->items) {
        if (e.text("id") == id) return &e;
    }
    return nullptr;
}
} // namespace

int runMemsearchTests(const std::string& tmp) {
    // ---- comparisons
    MCHECK(keep(Op::Equal, Type::U32, 1, 5, 5) && !keep(Op::Equal, Type::U32, 5, 4, 5));
    MCHECK(keep(Op::Changed, Type::U32, 1, 2, 0) && !keep(Op::Changed, Type::U32, 2, 2, 0));
    MCHECK(keep(Op::Unchanged, Type::U32, 2, 2, 0));
    MCHECK(keep(Op::Increased, Type::U8, 2, 3, 0) && !keep(Op::Increased, Type::U8, 3, 2, 0));
    MCHECK(keep(Op::Decreased, Type::U16, 3, 2, 0));
    MCHECK(keep(Op::IncreasedBy, Type::U32, 9, 10, 1) && !keep(Op::IncreasedBy, Type::U32, 9, 11, 1) &&
           !keep(Op::IncreasedBy, Type::U32, 10, 9, 0xFFFFFFFF));
    MCHECK(keep(Op::DecreasedBy, Type::U16, 10, 7, 3));
    MCHECK(keep(Op::NotEqual, Type::U32, 0, 4, 5) && !keep(Op::NotEqual, Type::U32, 0, 5, 5));
    MCHECK(keep(Op::Less, Type::U32, 0, 4, 5) && !keep(Op::Less, Type::U32, 0, 5, 5));
    MCHECK(keep(Op::Greater, Type::U32, 0, 6, 5) && !keep(Op::Greater, Type::U32, 0, 5, 5));
    MCHECK(keep(Op::Equal, Type::U32, 0, 7, 7, 0.5) && !keep(Op::Equal, Type::U32, 0, 7, 7.4, 0.5));   // integers: exact
    // s32: below zero
    MCHECK(asNumber(rawS32(-5), Type::S32) == -5 && asNumber(rawS32(-5), Type::U32) == 4294967291.0);
    MCHECK(keep(Op::Increased, Type::S32, rawS32(-5), rawS32(-3), 0) && !keep(Op::Increased, Type::U32, rawS32(-5), 3, 0));
    MCHECK(keep(Op::IncreasedBy, Type::S32, rawS32(-5), rawS32(-3), 2) && keep(Op::Less, Type::S32, 0, rawS32(-1), 0));
    MCHECK(keep(Op::DecreasedBy, Type::S32, rawS32(1), rawS32(-2), 3));
    // f32 / f64: a tolerance
    MCHECK(asNumber(rawF32(12.5f), Type::F32) == 12.5 && asNumber(rawF64(-0.25), Type::F64) == -0.25);
    MCHECK(keep(Op::Equal, Type::F32, 0, rawF32(12.4999f), 12.5, 0.01) && !keep(Op::Equal, Type::F32, 0, rawF32(12.4999f), 12.5, 0));
    MCHECK(keep(Op::Unchanged, Type::F32, rawF32(1.0f), rawF32(1.004f), 0, 0.01) &&
           !keep(Op::Changed, Type::F32, rawF32(1.0f), rawF32(1.004f), 0, 0.01));
    MCHECK(keep(Op::Changed, Type::F32, rawF32(1.0f), rawF32(1.004f), 0, 0));
    MCHECK(!keep(Op::Increased, Type::F32, rawF32(1.0f), rawF32(1.004f), 0, 0.01) &&
           keep(Op::Increased, Type::F32, rawF32(1.0f), rawF32(1.5f), 0, 0.01));
    MCHECK(keep(Op::IncreasedBy, Type::F64, rawF64(0.1), rawF64(0.3), 0.2, 1e-9));   // 0.3 - 0.1 isn't exactly 0.2
    MCHECK(keep(Op::DecreasedBy, Type::F32, rawF32(100.0f), rawF32(99.9f), 0.1, 0.001));
    const u64 nan32 = 0x7FC00000u, inf32 = 0x7F800000u;
    MCHECK(!keep(Op::Equal, Type::F32, 0, nan32, 0, 1e30) && !keep(Op::Changed, Type::F32, 0, inf32, 0, 0));
    MCHECK(keep(Op::Changed, Type::F32, nan32, rawF32(2.0f), 0, 0) && !keep(Op::Increased, Type::F32, nan32, rawF32(2.0f), 0, 0));
    // A flag: was 0, now not; or exactly these bits changed. Never on floats.
    MCHECK(keep(Op::BitFlip, Type::U8, 0, 1, 0) && keep(Op::BitFlip, Type::U8, 0, 0x80, 0) && !keep(Op::BitFlip, Type::U8, 1, 3, 0));
    MCHECK(!keep(Op::BitFlip, Type::U8, 0, 0, 0) && !keep(Op::BitFlip, Type::U8, 1, 0, 0));
    MCHECK(keep(Op::BitFlip, Type::U8, 4, 6, 2) && keep(Op::BitFlip, Type::U32, 6, 4, 2) && !keep(Op::BitFlip, Type::U8, 4, 7, 2));
    MCHECK(!keep(Op::BitFlip, Type::F32, 0, rawF32(1.0f), 0));
    // Types and numbers
    Type t = Type::U8;
    MCHECK(parseType("f64", t) && t == Type::F64 && !parseType("u64", t) && typeSize(Type::F64) == 8 && typeSize(Type::S32) == 4);
    MCHECK(numberText(3, Type::U32) == "3" && numberText(-7, Type::S32) == "-7" && numberText(12.5, Type::F32) == "12.5");
    MCHECK(numberText(asNumber(rawF32(0.1f), Type::F32), Type::F32) == "0.1" && numberText(-0.0, Type::F64) == "0");
    MCHECK(numberText(std::nan(""), Type::F32) == "0" && numberText(1e30, Type::F64) == "1e+30");

    // ---- a fake game: main's data, a heap block
    Bases b;
    b.main = 0x8000000;
    b.main_size = 0x40000;
    b.heap = 0x2000000000ull;
    b.heap_size = 0x10000000;
    FakeMem m;
    m.add(b.main + 0x20000, 0x8000, Kind::Main);
    m.add(b.heap + 0x200000, 0x180000, Kind::Heap);   // bigger than one 1 MB read
    m.add(0x7000000000ull, 0x1000, Kind::Other);
    MCHECK(b.text(b.main + 0x20010) == "main+20010" && b.text(b.heap + 0x200040) == "heap+200040");
    MCHECK(b.text(0x10) == "0x10");
    const std::vector<Region> both = inScope(m.regions, 3);
    MCHECK(both.size() == 2 && inScope(m.regions, 1).size() == 1 && inScope(m.regions, 2)[0].kind == Kind::Heap);

    const u64 gallery = b.heap + 0x200000 + 0x100048;   // in the second MB of the heap block
    const u64 decoy = b.main + 0x20100;
    m.put32(gallery, 1234);
    m.put32(decoy, 1234);
    const std::string c1 = tmp + "/ms_c1.bin", c2 = tmp + "/ms_c2.bin", c3 = tmp + "/ms_c3.bin";
    u64 n = 0;
    std::string why;
    double last = -1;
    MCHECK(searchKnown(both, m.reader(), Type::U32, 1234, 0, c1, n, why, [&](double p) { last = p; }) && n == 2);
    MCHECK(last >= 0 && last <= 1);
    std::vector<Cand> cs = readCands(c1, Type::U32, 0, 10);
    MCHECK(cs.size() == 2 && cs[0].addr == decoy && cs[1].addr == gallery && cs[1].value == 1234);
    MCHECK(readCands(c1, Type::U32, 1, 10).size() == 1);

    State s;
    s.tid = "010017A0128C4000";
    s.build = "0123456789ABCDEF";
    s.pid = 77;
    s.type = Type::U32;
    s.scope = 3;
    s.step = 1;
    s.count = n;
    s.bases = b;
    s.regions = both;
    s.history.push_back("u32 equal to 1234: 2");
    State back;
    MCHECK(parseState(writeState(s), back));
    MCHECK(back.tid == s.tid && back.build == s.build && back.pid == 77 && back.type == Type::U32 && back.count == 2 && !back.snapshot);
    MCHECK(back.regions.size() == 2 && back.regions[1].base == b.heap + 0x200000 && back.regions[1].kind == Kind::Heap);
    MCHECK(back.bases.heap == b.heap && back.bases.main_size == b.main_size && back.history.size() == 1);
    MCHECK(!parseState("garbage", back));
    State fs = s;
    fs.type = Type::F32;
    fs.eps = 0.01;
    MCHECK(parseState(writeState(fs), back) && back.type == Type::F32 && back.eps == 0.01);
    MCHECK(parseState("tid=0100\nwidth=2\n", back) && back.type == Type::U16);   // a search saved before typed searches

    // The player buys a gallery item: 1235.
    m.put32(gallery, 1235);
    MCHECK(refine(s, c1, m.reader(), Op::Increased, 0, c2, n, why) && n == 1);
    cs = readCands(c2, Type::U32, 0, 5);
    MCHECK(cs.size() == 1 && cs[0].addr == gallery && cs[0].value == 1235);
    MCHECK(refine(s, c1, m.reader(), Op::Equal, 1235, c3, n, why) && n == 1);
    MCHECK(refine(s, c1, m.reader(), Op::Unchanged, 0, c3, n, why) && n == 1 && readCands(c3, Type::U32, 0, 1)[0].addr == decoy);
    MCHECK(!refine(s, tmp + "/ms_none.bin", m.reader(), Op::Changed, 0, c3, n, why) && !why.empty());

    // ---- unknown value: a snapshot, then increased / increased by
    const u64 wins = b.heap + 0x200000 + 0x30;
    m.put16(wins, 5);
    State u = s;
    u.type = Type::U16;
    u.snapshot = true;
    const std::string snap = tmp + "/ms_snap.bin";
    MCHECK(snapshot(both, m.reader(), Type::U16, snap, n, why) && n == (0x8000 + 0x180000) / 2);
    u.count = n;
    m.put16(wins, 6);                      // a tournament won
    m.put16(b.main + 0x20400, 3);          // noise: something else went up by 3
    m.put32(gallery, 1000);                // and something went down
    MCHECK(refine(u, snap, m.reader(), Op::Increased, 0, c1, n, why) && n == 2);
    MCHECK(refine(u, snap, m.reader(), Op::IncreasedBy, 1, c2, n, why) && n == 1 && readCands(c2, Type::U16, 0, 1)[0].addr == wins);
    MCHECK(refine(u, snap, m.reader(), Op::Changed, 0, c3, n, why) && n == 3);   // wins, noise, gallery's low half
    u.snapshot = false;
    u.count = 1;
    m.put16(wins, 7);
    MCHECK(refine(u, c2, m.reader(), Op::IncreasedBy, 1, c3, n, why) && n == 1 && readCands(c3, Type::U16, 0, 1)[0].value == 7);

    // ---- other types, on a small clean memory
    {
        FakeMem f;
        f.add(b.main + 0x20000, 0x2000, Kind::Main);
        f.add(b.heap + 0x100000, 0x100000, Kind::Heap);   // exactly one 1 MB read
        const std::vector<Region> rs = inScope(f.regions, 3);
        const u64 hp = b.heap + 0x100040, hp2 = b.heap + 0x1FFFF8, mn = b.main + 0x20010;
        State fst = s;
        fst.regions = rs;
        // f32: health shown as 12.5; the other one is 12.4999 (rounding), a third is NaN.
        f.putF32(hp, 12.5f);
        f.putF32(mn, 12.4999f);
        f.put32(mn + 4, 0x7FC00000u);
        MCHECK(searchKnown(rs, f.reader(), Type::F32, 12.5, 0.01, c1, n, why) && n == 2);
        MCHECK(searchKnown(rs, f.reader(), Type::F32, 12.5, 0, c1, n, why) && n == 1);
        cs = readCands(c1, Type::F32, 0, 4);
        MCHECK(cs.size() == 1 && cs[0].addr == hp && asNumber(cs[0].value, Type::F32) == 12.5);
        fst.type = Type::F32;
        fst.eps = 0.01;
        MCHECK(searchKnown(rs, f.reader(), Type::F32, 12.5, 0.01, c1, n, why) && n == 2);
        f.putF32(hp, 10.0f);   // hit: -2.5
        MCHECK(refine(fst, c1, f.reader(), Op::DecreasedBy, 2.5, c2, n, why) && n == 1 && readCands(c2, Type::F32, 0, 1)[0].addr == hp);
        MCHECK(refine(fst, c1, f.reader(), Op::Less, 11, c2, n, why) && n == 1);
        MCHECK(refine(fst, c1, f.reader(), Op::NotEqual, 10, c2, n, why) && n == 1 && readCands(c2, Type::F32, 0, 1)[0].addr == mn);
        // f64: 8-byte records, read every 8 bytes; the last one of the region is found too.
        f.putF64(hp2, 3.25);
        MCHECK(searchKnown(rs, f.reader(), Type::F64, 3.25, 0, c1, n, why) && n == 1);
        cs = readCands(c1, Type::F64, 0, 4);
        MCHECK(cs.size() == 1 && cs[0].addr == hp2 && asNumber(cs[0].value, Type::F64) == 3.25);
        fst.type = Type::F64;
        fst.count = 1;
        f.putF64(hp2, 3.75);
        MCHECK(refine(fst, c1, f.reader(), Op::IncreasedBy, 0.5, c2, n, why) && n == 1);
        MCHECK(readCands(c2, Type::F64, 0, 1)[0].value == rawF64(3.75));
        // s32: a balance below zero
        f.put32(hp + 0x100, static_cast<u32>(-5));
        MCHECK(searchKnown(rs, f.reader(), Type::S32, -5, 0, c1, n, why) && n == 1);
        MCHECK(searchKnown(rs, f.reader(), Type::U32, -5, 0, c3, n, why) && n == 0);       // u32 can't be negative
        MCHECK(searchKnown(rs, f.reader(), Type::S32, 4294967291.0, 0, c3, n, why) && n == 0);
        fst.type = Type::S32;
        fst.count = 1;
        f.put32(hp + 0x100, static_cast<u32>(-3));
        MCHECK(refine(fst, c1, f.reader(), Op::IncreasedBy, 2, c2, n, why) && n == 1);
        MCHECK(asNumber(readCands(c2, Type::S32, 0, 1)[0].value, Type::S32) == -3);
        u64 rv = 0;
        MCHECK(readValue(f.reader(), hp + 0x100, Type::S32, rv) && asNumber(rv, Type::S32) == -3);
        // A flag (u8 snapshot): one byte goes 0 -> 1, another 4 -> 6 (bit 1), a third 0 -> 0x80.
        const u64 flag = b.main + 0x20100, bits = b.main + 0x20101, other = b.heap + 0x100200;
        f.put8(bits, 4);
        State fl = fst;
        fl.type = Type::U8;
        fl.snapshot = true;
        MCHECK(snapshot(rs, f.reader(), Type::U8, snap, n, why) && n == 0x2000 + 0x100000);
        fl.count = n;
        f.put8(flag, 1);
        f.put8(bits, 6);
        f.put8(other, 0x80);
        MCHECK(refine(fl, snap, f.reader(), Op::BitFlip, 0, c1, n, why) && n == 2);
        cs = readCands(c1, Type::U8, 0, 4);
        MCHECK(cs.size() == 2 && cs[0].addr == flag && cs[1].addr == other && cs[1].value == 0x80);
        MCHECK(refine(fl, snap, f.reader(), Op::BitFlip, 2, c2, n, why) && n == 1 && readCands(c2, Type::U8, 0, 1)[0].addr == bits);
        fl.snapshot = false;
        fl.count = 2;
        f.put8(flag, 0);
        MCHECK(refine(fl, c1, f.reader(), Op::BitFlip, 1, c3, n, why) && n == 1 && readCands(c3, Type::U8, 0, 1)[0].addr == flag);
    }

    // ---- pointer paths to a heap value
    // main+20200 -> object at heap+200100, counter at +48. main+20300 -> table at heap+210000, its +18 -> the object.
    const u64 obj = b.heap + 0x200100, table = b.heap + 0x210000, counter = obj + 0x48;
    m.put32(counter, 42);
    m.put64(b.main + 0x20200, obj);
    m.put64(b.main + 0x20300, table);
    m.put64(table + 0x18, obj);
    PointerOptions po;
    po.depth = 2;
    po.max_offset = 0x100;
    bool capped = true;
    std::vector<Chain> chains = pointerSearch(both, b, m.reader(), counter, po, capped);
    MCHECK(!capped && chains.size() == 2);
    if (chains.size() == 2) {
        MCHECK(chains[0].text() == "[main+20200]+48");
        MCHECK(chains[1].text() == "[[main+20300]+18]+48");
        u64 a = 0;
        MCHECK(resolve(chains[1], b, m.reader(), a) && a == counter);
    }
    po.depth = 1;
    MCHECK(pointerSearch(both, b, m.reader(), counter, po, capped).size() == 1);
    po.max_offset = 0x40;   // the counter is further into its object
    MCHECK(pointerSearch(both, b, m.reader(), counter, po, capped).empty());
    // After a "restart", the object moved: the chain still reads the counter, a plain heap address doesn't.
    m.put64(b.main + 0x20200, obj + 0x1000);
    m.put32(obj + 0x1000 + 0x48, 43);
    Chain c;
    u64 a = 0;
    u64 v = 0;
    MCHECK(parseChain("[main+20200]+48", c) && resolve(c, b, m.reader(), a) && readValue(m.reader(), a, Type::U32, v) && v == 43);
    MCHECK(parseChain("[[main+1]]+2", c) && c.offsets.size() == 3 && c.offsets[1] == 0 && c.text() == "[[main+1]+0]+2");
    MCHECK(parseChain("main+2D21A90", c) && c.offsets.size() == 1 && c.text() == "main+2D21A90");
    MCHECK(!parseChain("[main+1", c) && !parseChain("heap+5", c) && !parseChain("[main+1]+", c));
    m.put64(b.main + 0x20300, 0);
    MCHECK(parseChain("[[main+20300]+18]+48", c) && !resolve(c, b, m.reader(), a));

    // ---- achievements and targets
    MCHECK(targetFromText("Purchase 100 gallery items") == 100);
    MCHECK(targetFromText("Win 1,000 online matches") == 1000);
    MCHECK(targetFromText("Clear 10.000 battles") == 10000);
    MCHECK(targetFromText("Clear the Part 3 panels") == 3);
    MCHECK(targetFromText("Finish the game") == 1);
    MCHECK(targetFromText("Win 12, then 3") == 12);

    const std::string tnx = R"({"title_id": "010017A0128C4000", "name": "JoJo", "achievements": [
      {"id": "gallery_100", "name": "Collector", "desc": "Purchase 100 gallery items", "rule": {"type": "save", "file": "x"}},
      {"id": "hook_one", "name": "Hooked", "_source": "trophyscout-hook", "rule": {"type": "memory", "builds": {"AA": "main+1"}}},
      {"id": "no_rule", "name": "Empty"}]})";
    const std::string ref = "# source: Steam 1372110 JoJo\n"
                            "ACH_GALLERY_100 | Collector | Purchase 100 gallery items\n"
                            "ACH_ONLINE_100 | Online Warrior | Win 100 online matches | hidden\n";
    std::vector<Achievement> achs = achievementsFor(tnx, ref);
    MCHECK(achs.size() == 4);
    if (achs.size() == 4) {
        MCHECK(achs[0].id == "gallery_100" && achs[0].from == "TrophyNX list");
        MCHECK(achs[3].id == "ACH_ONLINE_100" && achs[3].hidden && achs[3].desc == "Win 100 online matches");
    }
    MCHECK(achievementsFor("", ref).size() == 2 && achievementsFor("not json", "").empty());

    // ---- rules into TrophyNX's list
    RuleSpec r;
    r.address = "[main+20200]+48";
    r.type = Type::U32;
    r.target = 100;
    r.max = 99999;
    r.build = "0123456789ABCDEF";
    std::string out, what;
    Achievement online;
    online.id = "ACH_ONLINE_100";
    online.name = "Online Warrior";
    online.desc = "Win 100 online matches";
    // A new list.
    MCHECK(addRule("", "010017A0128C4000", "JoJo", online, r, out, what, why));
    json::Value root;
    MCHECK(json::parse(out, root, why) && root.text("title_id") == "010017A0128C4000");
    const json::Value* e = findAch(root, "ach_online_100");
    MCHECK(e && e->text("_source") == kMemsearchSource && e->get("rule"));
    if (e && e->get("rule")) {
        const json::Value& rule = *e->get("rule");
        MCHECK(rule.text("type") == "memory" && rule.text("value_type") == "u32" && rule.text("cmp") == ">=");
        MCHECK(rule.get("target")->s == "100" && rule.get("max")->s == "99999");
        MCHECK(rule.get("builds")->text("0123456789ABCDEF") == "[main+20200]+48");
    }
    // The same rule for another build: one more key, nothing replaced.
    RuleSpec r2 = r;
    r2.build = "FEDCBA9876543210";
    r2.address = "[main+30200]+48";
    std::string out2;
    MCHECK(addRule(out, "010017A0128C4000", "JoJo", online, r2, out2, what, why) && what.find("Added build") == 0);
    MCHECK(json::parse(out2, root, why) && (e = findAch(root, "ach_online_100")) != nullptr);
    if (e) MCHECK(e->get("rule")->get("builds")->members.size() == 2);
    MCHECK(root.get("achievements")->items.size() == 1);

    // An existing list: its other achievements stay; a save rule is replaced and kept beside.
    Achievement collector = achs[0];
    MCHECK(addRule(tnx, "010017A0128C4000", "JoJo", collector, r, out, what, why));
    MCHECK(json::parse(out, root, why) && root.get("achievements")->items.size() == 3);
    e = findAch(root, "gallery_100");
    MCHECK(e && e->get("rule")->text("type") == "memory" && e->get("_rule_before_memsearch") &&
           e->get("_rule_before_memsearch")->text("type") == "save" && e->get("_memsearch"));
    MCHECK(findAch(root, "no_rule") && !findAch(root, "no_rule")->get("rule"));
    // The unlock hook's entry: its rule goes to _hook_rule, the entry stops being the hook's (uninstall keeps it).
    Achievement hooked;
    hooked.id = "hook_one";
    hooked.name = "Hooked";
    MCHECK(addRule(tnx, "010017A0128C4000", "JoJo", hooked, r, out, what, why));
    MCHECK(json::parse(out, root, why) && (e = findAch(root, "hook_one")) != nullptr);
    if (e) MCHECK(e->text("_source") == kMemsearchSource && e->get("_hook_rule") && e->get("rule")->text("value_type") == "u32");
    // Found by name when the list has another id.
    Achievement byname;
    byname.id = "ACH_GALLERY_100";
    byname.name = "Collector";
    MCHECK(addRule(tnx, "010017A0128C4000", "JoJo", byname, r, out, what, why) && json::parse(out, root, why));
    MCHECK(root.get("achievements")->items.size() == 3);
    MCHECK(!addRule("{broken", "010017A0128C4000", "JoJo", online, r, out, what, why) && !why.empty());
    RuleSpec bad = r;
    bad.build.clear();
    MCHECK(!addRule("", "T", "G", online, bad, out, what, why));

    // ---- richer rules: floats, bit flags, "change"
    MCHECK(suggestedMax(Type::U8, ">=", 5, true) == 0 && suggestedMax(Type::U32, ">=", 5, false) == 0);
    MCHECK(suggestedMax(Type::U32, ">=", 100, true) == 9999999 && suggestedMax(Type::U32, ">=", 5e6, true) == 5e7);
    MCHECK(suggestedMax(Type::S32, ">=", 1e9, true) == 2147483647.0 && suggestedMax(Type::U32, "&", 4, true) == 0);
    MCHECK(suggestedMax(Type::F32, ">=", 12.5, true) == 9999999);
    RuleSpec fr;
    fr.address = "[main+20200]+48";
    fr.build = "0123456789ABCDEF";
    fr.type = Type::F32;
    fr.target = 12.5;
    fr.max = suggestedMax(fr.type, fr.cmp, fr.target, true);
    MCHECK(checkRule(fr, why) && describe(fr) == "f32 at [main+20200]+48 >= 12.5, max 9999999");
    MCHECK(addRule("", "010017A0128C4000", "JoJo", online, fr, out, what, why) && json::parse(out, root, why));
    e = findAch(root, "ach_online_100");
    if (e) {
        const json::Value& rule = *e->get("rule");
        MCHECK(rule.text("value_type") == "f32" && rule.get("target")->s == "12.5" && rule.get("max")->s == "9999999");
        MCHECK(rule.get("target")->type == json::Value::Number && !rule.get("change"));
    }
    MCHECK(out.find("\"target\": 12.5") != std::string::npos);   // a plain JSON number
    RuleSpec flagr;
    flagr.address = "main+20100";
    flagr.build = "0123456789ABCDEF";
    flagr.type = Type::U8;
    flagr.cmp = "&";
    flagr.target = 4;
    flagr.change = "becomes";
    MCHECK(checkRule(flagr, why) && describe(flagr) == "u8 at main+20100 & 0x4, becomes");
    MCHECK(addRule("", "010017A0128C4000", "JoJo", online, flagr, out, what, why) && json::parse(out, root, why));
    e = findAch(root, "ach_online_100");
    if (e) {
        const json::Value& rule = *e->get("rule");
        MCHECK(rule.text("cmp") == "&" && rule.text("target") == "0x4" && rule.get("target")->type == json::Value::String);
        MCHECK(rule.text("change") == "becomes" && !rule.get("max") && rule.text("value_type") == "u8");
    }
    RuleSpec inc = r;
    inc.type = Type::S32;
    inc.target = 500;
    inc.change = "increase";
    MCHECK(checkRule(inc, why) && describe(inc) == "s32 at [main+20200]+48 >= 500, rise this session, max 99999");
    MCHECK(addRule(out, "010017A0128C4000", "JoJo", online, inc, out2, what, why) && json::parse(out2, root, why));
    e = findAch(root, "ach_online_100");
    // Another kind of rule (change, type): replaces the flag rule, no build added to it.
    if (e) MCHECK(e->get("rule")->text("change") == "increase" && e->get("rule")->get("builds")->members.size() == 1);
    MCHECK(what.find("Added build") == std::string::npos);
    // TrophyNX couldn't use these.
    RuleSpec no = fr;
    no.cmp = "==";
    MCHECK(!checkRule(no, why) && why.find("exactly") != std::string::npos);
    MCHECK(!addRule("", "T", "G", online, no, out, what, why));
    no.cmp = "&";
    MCHECK(!checkRule(no, why));
    no = flagr;
    no.target = 0;
    MCHECK(!checkRule(no, why));
    no.target = 256;   // doesn't fit a u8
    MCHECK(!checkRule(no, why));
    no = flagr;
    no.change = "increase";
    MCHECK(!checkRule(no, why));
    no = fr;
    no.cmp = "=>";
    MCHECK(!checkRule(no, why));
    no = fr;
    no.change = "grow";
    MCHECK(!checkRule(no, why));
    no = fr;
    no.target = std::nan("");
    MCHECK(!checkRule(no, why));

    // On the "SD card": the list, then its .bak.
    const std::string sd = tmp + "/ms_sd";
    const std::string list = sd + "/switch/TrophyNX/games/010017A0128C4000.json";
    std::remove(list.c_str());   // left by an earlier run in the same folder
    std::remove((list + ".bak").c_str());
    MCHECK(writeRule(sd, "010017A0128C4000", "JoJo", online, r, what, why));
    const std::string first = slurp(list);
    MCHECK(!first.empty() && slurp(list + ".bak").empty());
    MCHECK(writeRule(sd, "010017A0128C4000", "JoJo", collector, r, what, why));
    MCHECK(slurp(list + ".bak") == first && slurp(list).find("Collector") != std::string::npos);

    // JSON \u escapes: a pair is one code point; a high surrogate before another escape keeps that escape.
    {
        json::Value j;
        std::string w;
        MCHECK(json::parse("[\"\\ud83d\\ude00\", \"\\ud800\\u0041\", \"\\udc00\"]", j, w) && j.items.size() == 3);
        MCHECK(j.items[0].s == "\xF0\x9F\x98\x80");
        MCHECK(j.items[1].s == "\xEF\xBF\xBD" "A");
        MCHECK(j.items[2].s == "\xEF\xBF\xBD");
    }

    for (const char* f : {"/ms_c1.bin", "/ms_c2.bin", "/ms_c3.bin", "/ms_snap.bin"}) std::remove((tmp + f).c_str());
    if (g_fail == 0) std::printf("memsearch: all tests passed\n");
    return g_fail;
}
