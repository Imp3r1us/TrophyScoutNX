// The memory search (source/memsearch.cpp) on a fake game memory: first searches, refinements, pointer paths, and
// the TrophyNX rules it writes.
#include "json.h"
#include "memsearch.h"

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
    MCHECK(keep(Op::Equal, 1, 5, 5, 4) && !keep(Op::Equal, 5, 4, 5, 4));
    MCHECK(keep(Op::Changed, 1, 2, 0, 4) && !keep(Op::Changed, 2, 2, 0, 4));
    MCHECK(keep(Op::Unchanged, 2, 2, 0, 4));
    MCHECK(keep(Op::Increased, 2, 3, 0, 1) && !keep(Op::Increased, 3, 2, 0, 1));
    MCHECK(keep(Op::Decreased, 3, 2, 0, 2));
    MCHECK(keep(Op::IncreasedBy, 9, 10, 1, 4) && !keep(Op::IncreasedBy, 9, 11, 1, 4) && !keep(Op::IncreasedBy, 10, 9, 0xFFFFFFFF, 4));
    MCHECK(keep(Op::DecreasedBy, 10, 7, 3, 2));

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
    MCHECK(searchKnown(both, m.reader(), 4, 1234, c1, n, why, [&](double p) { last = p; }) && n == 2);
    MCHECK(last >= 0 && last <= 1);
    std::vector<Cand> cs = readCands(c1, 0, 10);
    MCHECK(cs.size() == 2 && cs[0].addr == decoy && cs[1].addr == gallery && cs[1].value == 1234);
    MCHECK(readCands(c1, 1, 10).size() == 1);

    State s;
    s.tid = "010017A0128C4000";
    s.build = "0123456789ABCDEF";
    s.pid = 77;
    s.width = 4;
    s.scope = 3;
    s.step = 1;
    s.count = n;
    s.bases = b;
    s.regions = both;
    s.history.push_back("u32 equal to 1234: 2");
    State back;
    MCHECK(parseState(writeState(s), back));
    MCHECK(back.tid == s.tid && back.build == s.build && back.pid == 77 && back.width == 4 && back.count == 2 && !back.snapshot);
    MCHECK(back.regions.size() == 2 && back.regions[1].base == b.heap + 0x200000 && back.regions[1].kind == Kind::Heap);
    MCHECK(back.bases.heap == b.heap && back.bases.main_size == b.main_size && back.history.size() == 1);
    MCHECK(!parseState("garbage", back));

    // The player buys a gallery item: 1235.
    m.put32(gallery, 1235);
    MCHECK(refine(s, c1, m.reader(), Op::Increased, 0, c2, n, why) && n == 1);
    cs = readCands(c2, 0, 5);
    MCHECK(cs.size() == 1 && cs[0].addr == gallery && cs[0].value == 1235);
    MCHECK(refine(s, c1, m.reader(), Op::Equal, 1235, c3, n, why) && n == 1);
    MCHECK(refine(s, c1, m.reader(), Op::Unchanged, 0, c3, n, why) && n == 1 && readCands(c3, 0, 1)[0].addr == decoy);
    MCHECK(!refine(s, tmp + "/ms_none.bin", m.reader(), Op::Changed, 0, c3, n, why) && !why.empty());

    // ---- unknown value: a snapshot, then increased / increased by
    const u64 wins = b.heap + 0x200000 + 0x30;
    m.put16(wins, 5);
    State u = s;
    u.width = 2;
    u.snapshot = true;
    const std::string snap = tmp + "/ms_snap.bin";
    MCHECK(snapshot(both, m.reader(), 2, snap, n, why) && n == (0x8000 + 0x180000) / 2);
    u.count = n;
    m.put16(wins, 6);                      // a tournament won
    m.put16(b.main + 0x20400, 3);          // noise: something else went up by 3
    m.put32(gallery, 1000);                // and something went down
    MCHECK(refine(u, snap, m.reader(), Op::Increased, 0, c1, n, why) && n == 2);
    MCHECK(refine(u, snap, m.reader(), Op::IncreasedBy, 1, c2, n, why) && n == 1 && readCands(c2, 0, 1)[0].addr == wins);
    MCHECK(refine(u, snap, m.reader(), Op::Changed, 0, c3, n, why) && n == 3);   // wins, noise, gallery's low half
    u.snapshot = false;
    u.count = 1;
    m.put16(wins, 7);
    MCHECK(refine(u, c2, m.reader(), Op::IncreasedBy, 1, c3, n, why) && n == 1 && readCands(c3, 0, 1)[0].value == 7);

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
    u32 v = 0;
    MCHECK(parseChain("[main+20200]+48", c) && resolve(c, b, m.reader(), a) && readValue(m.reader(), a, 4, v) && v == 43);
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
    r.width = 4;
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

    // On the "SD card": the list, then its .bak.
    const std::string sd = tmp + "/ms_sd";
    MCHECK(writeRule(sd, "010017A0128C4000", "JoJo", online, r, what, why));
    const std::string list = sd + "/switch/TrophyNX/games/010017A0128C4000.json";
    const std::string first = slurp(list);
    MCHECK(!first.empty() && slurp(list + ".bak").empty());
    MCHECK(writeRule(sd, "010017A0128C4000", "JoJo", collector, r, what, why));
    MCHECK(slurp(list + ".bak") == first && slurp(list).find("Collector") != std::string::npos);

    for (const char* f : {"/ms_c1.bin", "/ms_c2.bin", "/ms_c3.bin", "/ms_snap.bin"}) std::remove((tmp + f).c_str());
    if (g_fail == 0) std::printf("memsearch: all tests passed\n");
    return g_fail;
}
