// Discovery pieces: the structural patch check (hook::verifyImage), function roles, candidate ranking and confidence
// (discovery.h), external-list mapping outcomes, and the recording observations' comparison (observe.h).
#include "discovery.h"
#include "hook.h"
#include "observe.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {
int g_fail = 0;
#define DCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

void put32(std::vector<u8>& v, u32 x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<u8>(x >> (8 * i)));
}
void wr32(std::vector<u8>& m, u64 at, u32 x) { std::memcpy(&m[at], &x, 4); }

struct Ips {
    std::vector<u8> b{'I', 'P', 'S', '3', '2'};
    void rec(u64 addr, const std::vector<u32>& words) {
        const u64 off = addr + 0x100;
        b.push_back(static_cast<u8>(off >> 24));
        b.push_back(static_cast<u8>(off >> 16));
        b.push_back(static_cast<u8>(off >> 8));
        b.push_back(static_cast<u8>(off));
        b.push_back(static_cast<u8>((words.size() * 4) >> 8));
        b.push_back(static_cast<u8>(words.size() * 4));
        for (u32 w : words) put32(b, w);
    }
    std::vector<u8> done() const {
        std::vector<u8> x = b;
        x.insert(x.end(), {'E', 'E', 'O', 'F'});
        return x;
    }
};

u32 bTo(u64 from, u64 to) { return 0x14000000u | (static_cast<u32>((static_cast<s64>(to) - static_cast<s64>(from)) / 4) & 0x3FFFFFFu); }

// main: .text 0x0-0x1000, cave room up to .rodata at 0x1200, .bss ends 0x1F00, page end 0x2000.
constexpr u64 kText = 0x1000, kRo = 0x1200, kEnd = 0x1F00, kMapped = 0x2000;
constexpr u64 kFunc = 0x100, kCave = 0x1000;
constexpr u32 kStp = 0xA9BF7BFDu;   // stp x29, x30, [sp, #-16]!

std::vector<u8> image() {
    std::vector<u8> m(0x1800, 0);
    for (u64 a = 0; a < kText; a += 4) wr32(m, a, 0xD503201Fu);   // nop
    wr32(m, kFunc, kStp);
    wr32(m, kFunc + 4, 0xD65F03C0u);
    return m;
}

hook::Result hooked(const std::vector<u32>& cave_code, u64 cave = kCave, u32 first = kStp, u64 bits = kEnd + 4) {
    hook::Result r;
    r.ok = true;
    r.build_id = "0011223344556677";
    r.counter = kEnd;
    r.bits = bits;
    hook::Target t;
    t.method = "Game.AchievementManager.UnlockAchievement(id)";
    t.address = kFunc;
    t.arg_register = 1;
    t.first_instruction = first;
    t.cave = cave;
    r.hooks.push_back(t);
    for (int i = 0; i < 18; ++i) r.achievements.push_back({"ACH_" + std::to_string(i), i, "", "", false});
    Ips ips;
    ips.rec(cave, cave_code);
    ips.rec(kFunc, {bTo(kFunc, cave)});
    r.ips = ips.done();
    return r;
}

void verifyTests() {
    const std::vector<u8> m = image();
    std::vector<std::string> p;
    const std::vector<u32> cave = hook::caveCode(kCave, kEnd, kEnd + 4, 1, 19, kStp, kFunc + 4);
    {   // A correct hook passes.
        hook::Result r = hooked(cave);
        DCHECK(hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
        DCHECK(p.empty());
    }
    {   // Another build: the hooked function starts with something else.
        hook::Result r = hooked(cave, kCave, 0xD10083FFu);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
        DCHECK(!p.empty() && p[0].find("another build") != std::string::npos);
    }
    {   // The cave in .rodata.
        hook::Result r = hooked(hook::caveCode(0x1300, kEnd, kEnd + 4, 1, 19, kStp, kFunc + 4), 0x1300);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
    {   // No way back: the cave's last word (b back) cut.
        std::vector<u32> cut = cave;
        cut.pop_back();
        cut.push_back(0xD503201Fu);
        hook::Result r = hooked(cut);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
        bool said = false;
        for (const auto& x : p) said = said || x.find("no way back") != std::string::npos;
        DCHECK(said);
    }
    {   // Bits past the page end.
        hook::Result r = hooked(cave, kCave, kStp, kMapped - 1);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
    {   // Malformed IPS: no end marker; a record cut short.
        hook::Result r = hooked(cave);
        r.ips.resize(r.ips.size() - 4);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
        r = hooked(cave);
        r.ips.resize(12);
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
    {   // The entry branches somewhere other than its cave.
        hook::Result r = hooked(cave);
        r.hooks[0].cave = kCave + 0x40;
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
    {   // Overlapping records with different bytes.
        hook::Result r = hooked(cave);
        r.ips.resize(r.ips.size() - 4);
        Ips extra;
        extra.b = r.ips;
        extra.rec(kCave + 8, {0x12345678u});
        r.ips = extra.done();
        DCHECK(!hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
    {   // A relocated PC-relative first instruction (adrp x8, page +0): rebuilt in the cave, still a way back.
        std::vector<u8> m2 = m;
        const u32 adrp = 0x90000008u;
        wr32(m2, kFunc, adrp);
        std::vector<u32> c = hook::caveCode(kCave, kEnd, kEnd + 4, 1, 19, 0, 0);
        c.resize(c.size() - 2);   // drop the plain replay and b back: appendMoved writes them for an adrp
        hook::appendMoved(c, kCave, adrp, kFunc, kFunc + 4);
        hook::Result r = hooked(c, kCave, adrp);
        DCHECK(hook::verifyImage(m2, 0, kText, kRo, kEnd, kMapped, r, p));
        DCHECK(!hook::movable(0x9C000000u));   // ldr q0, literal: refused, never guessed
    }
    {   // No hook: nothing to check, true.
        hook::Result r;
        DCHECK(hook::verifyImage(m, 0, kText, kRo, kEnd, kMapped, r, p));
    }
}

void roleTests() {
    std::string why;
    using discovery::Role;
    DCHECK(discovery::classify("Game.AchievementManager.UnlockAchievement(id)", why) == Role::Unlock);
    DCHECK(discovery::classify("PlatformManager.TriggerAchievementUnlock(type)", why) == Role::Unlock);
    DCHECK(discovery::classify("Achievements::AwardAchievement", why) == Role::Unlock);
    DCHECK(discovery::classify("SteamUserStats.SetAchievement(name)", why) == Role::Unlock);
    DCHECK(discovery::classify("Game.AchievementManager.IsAchievementUnlocked(id)", why) == Role::Query);
    DCHECK(discovery::classify("GetAchievement", why) == Role::Query);
    DCHECK(discovery::classify("ResetAllAchievements", why) == Role::Reset);
    DCHECK(discovery::classify("LoadAchievements", why) == Role::Reset);
    DCHECK(discovery::classify("UI.AchievementPopup.ShowAchievementUnlocked(a)", why) == Role::Ui);
    DCHECK(discovery::classify("OnAchievementUnlocked", why) == Role::Ui);
    DCHECK(discovery::classify("IncrementAchievementProgress", why) == Role::Progress);
    DCHECK(discovery::classify("SyncAchievementUnlockState", why) == Role::Restore);
    DCHECK(discovery::classify("BossController.OnBossDefeated", why) == Role::EventProxy);
    DCHECK(discovery::classify("StartBossFight", why) != Role::Reset);
    DCHECK(discovery::classify("Player.Update", why) == Role::Unknown);
}

void rankTests() {
    hook::Result r;
    r.ok = true;
    hook::Target t;
    t.method = "Game.AchievementManager.UnlockAchievement(id)";
    t.address = 0x1000;
    t.arg_register = 1;
    r.hooks.push_back(t);
    r.enum_name = "Game.AchievementId";
    for (int i = 0; i < 4; ++i) r.achievements.push_back({"ACH_" + std::to_string(i), i, "", "", false});
    r.log = {"  candidate Game.AchievementManager.UnlockAchievement(id) at 0x1000",
             "  candidate Game.Steam.SteamAchievements.Unlock(id) at 0x2000 (string id)",
             "  left out Game.Old.AchievementWriter.UnlockAchievement(id): no code on Switch",
             "  left out Game.Ui.AchievementToast.Unlock(id): starts with a PC-relative instruction (90000008)",
             "  left out Game.AchievementManager.CheckUnlock(id): 3 of 4 callers test its result right away (a check, not an unlock)"};
    std::vector<discovery::FunctionCandidate> cs = discovery::fromResult(r);
    DCHECK(cs.size() == 5);
    DCHECK(cs[0].selected && cs[0].address == 0x1000);
    DCHECK(cs[0].id_source.rfind("enum", 0) == 0 || cs[0].id_source.rfind("number", 0) == 0);
    std::vector<hook::CodeFacts> f(2);
    f[0].address = 0x1000;
    f[0].in_text = true;
    f[0].direct_calls = 6;
    f[0].pointers = 1;
    f[1].address = 0x2000;
    f[1].in_text = true;   // nothing calls the Steam wrapper on Switch
    discovery::addFacts(cs, f);
    discovery::rank(cs, r, 4);
    DCHECK(cs[0].function == t.method && cs[0].confidence == "high");
    DCHECK(cs[0].state == discovery::CodeState::Called);
    const discovery::FunctionCandidate *steam = nullptr, *old = nullptr, *check = nullptr, *pcrel = nullptr;
    for (const auto& c : cs) {
        if (c.function.find("Steam") != std::string::npos) steam = &c;
        if (c.function.find("Old.") != std::string::npos) old = &c;
        if (c.function.find("CheckUnlock") != std::string::npos) check = &c;
        if (c.function.find("Toast") != std::string::npos) pcrel = &c;
    }
    DCHECK(steam && steam->state == discovery::CodeState::Uncalled && steam->score < cs[0].score);
    DCHECK(old && old->state == discovery::CodeState::Stripped && old->confidence == "none");
    DCHECK(check && check->role == discovery::Role::Query && check->confidence == "none");
    DCHECK(pcrel && pcrel->state == discovery::CodeState::Inaccessible);
    // A name alone never gets past "low", however many words it has.
    hook::Result n;
    n.log = {"  left out Game.AchievementSystem.UnlockAchievementNow(x): its code is shared with other methods"};
    std::vector<discovery::FunctionCandidate> one = discovery::fromResult(n);
    discovery::rank(one, n, 0);
    DCHECK(one.size() == 1 && (one[0].confidence == "low" || one[0].confidence == "none"));
    // An emptied body that the game still calls: called_stub, and a point for it.
    std::vector<discovery::FunctionCandidate> st = discovery::fromResult(r);
    std::vector<hook::CodeFacts> sf(1);
    sf[0].address = 0x1000;
    sf[0].in_text = true;
    sf[0].stub = true;
    sf[0].direct_calls = 18;
    discovery::addFacts(st, sf);
    DCHECK(st[0].state == discovery::CodeState::CalledStub);
    json::Value j = discovery::toJson(cs);
    DCHECK(j.items.size() == cs.size() && j.items[0].text("confidence") == "high" && j.items[0].get("evidence")->items.size() >= 3);
}

void mappingTests() {
    Analysis a;
    AchievementEnum e;
    e.name = "Game.AchievementId";
    e.members = {{"ACH_BOSS", 0}, {"ACH_MOON_CLOAK", 1}, {"FIRST_STEPS", 2}};
    a.achievement_enums.push_back(e);
    auto ref = [&](const std::string& id, const std::string& name, const std::string& found, const std::string& how, size_t seen) {
        RefAchievement x;
        x.id = id;
        x.name = name;
        x.found = found;
        x.how = how;
        x.seen_count = seen;
        if (seen) x.seen.push_back({"name", name, "romfs:/loc/en.json", 0, ""});
        a.reference.push_back(x);
    };
    ref("ACH_BOSS", "Boss", "ACH_BOSS", "id", 0);
    ref("NEW_ACHIEVEMENT_1_2", "First Steps", "FIRST_STEPS", "name", 0);
    ref("ACH_CLK_MOON", "Moon Cloak", "ACH_MOON_CLOAK", "guess", 0);
    ref("ACH_SECRET", "Secret Ending", "", "", 2);
    ref("ACH_DLC", "DLC Boss", "", "", 0);
    const std::vector<discovery::Mapping> m = discovery::mapReference(a);
    DCHECK(m.size() == 5);
    DCHECK(m[0].outcome == "confirmed_identifier");
    DCHECK(m[1].outcome == "inferred_strong");
    DCHECK(m[2].outcome == "ambiguous");    // words only, its text not seen
    DCHECK(m[3].outcome == "ambiguous");    // text seen, no identifier
    DCHECK(m[4].outcome == "likely_absent"); // the enum is complete and it is nowhere
    // No achievement identifiers at all: no evidence, never "absent".
    Analysis b;
    b.reference = {a.reference[4]};
    const std::vector<discovery::Mapping> mb = discovery::mapReference(b);
    DCHECK(mb.size() == 1 && mb[0].outcome == "no_evidence");
    json::Value j = discovery::mappingJson(m);
    DCHECK(j.get("counts")->text("likely_absent").empty() && j.get("counts")->get("likely_absent")->s == "1");
}

void observeTests() {
    using observe::Checkpoint;
    Checkpoint c;
    c.pid = 0x51;
    c.build = "0011223344556677";
    c.label = "idle";
    c.counters = {0, 0, 0};
    std::string file = observe::append("", c);
    std::vector<Checkpoint> back = observe::parse(file);
    DCHECK(back.size() == 1 && back[0].seq == 1 && back[0].label == "idle" && back[0].counters.size() == 3);
    // Bad lines skipped and counted; labels with spaces refused.
    size_t bad = 0;
    DCHECK(observe::parse("tso1 1 51 00 idle zz\ntso1 x\nnonsense\n", &bad).empty() && bad == 3);
    // Bounded.
    std::string big;
    for (int i = 0; i < 80; ++i) big = observe::append(big, c);
    DCHECK(observe::parse(big).size() == observe::kMaxCheckpoints);

    // f0 runs all the time, f1 only after the action (twice), f2 once, f3 never. Then the game restarts (pid).
    std::vector<Checkpoint> cps;
    auto cp = [&](const char* label, std::vector<u8> v, u64 pid = 0x51) {
        Checkpoint x;
        x.pid = pid;
        x.build = "0011223344556677";
        x.label = label;
        x.counters = v;
        cps.push_back(x);
    };
    cp("unlabeled", {10, 0, 0, 0});
    cp("idle", {20, 0, 0, 0});
    cp("action:ACH_BOSS", {30, 1, 1, 0});
    cp("idle", {40, 1, 1, 0});
    cp("action:ACH_BOSS", {50, 2, 1, 0});
    cp("action:ACH_BOSS", {255, 3, 1, 0});
    cp("action:ACH_BOSS", {4, 9, 1, 0}, 0x99);   // another run: not compared with the last
    const std::vector<std::string> names = {"Player.Update", "Boss.OnDefeated", "Menu.Open", "Shop.Buy"};
    observe::Comparison r = observe::compare(cps, names, "0011223344556677");
    DCHECK(r.intervals == 5 && r.idle == 2 && r.action == 3 && r.skipped == 1);
    DCHECK(!r.ranked.empty() && r.ranked[0].name == "Boss.OnDefeated");
    DCHECK(r.ranked[0].verdict == observe::Verdict::Reproducible && r.ranked[0].same_count);
    bool bg = false, once = false;
    for (const auto& s : r.ranked) {
        if (s.name == "Player.Update") bg = s.verdict == observe::Verdict::Background;   // wrapped 205 runs still counted
        if (s.name == "Menu.Open") once = s.verdict == observe::Verdict::CorrelatedOnce;
        DCHECK(s.name != "Shop.Buy");
    }
    DCHECK(bg && once);
    // Without an idle interval nothing is better than "no control".
    std::vector<Checkpoint> nc = {cps[1], cps[2], cps[4]};
    nc[1].label = "action";
    nc[2].label = "action";
    observe::Comparison r2 = observe::compare(nc, names);
    for (const auto& s : r2.ranked) DCHECK(s.verdict == observe::Verdict::CorrelatedNoControl);
    // No action at all: a note, no ranking.
    observe::Comparison r3 = observe::compare({cps[0], cps[1]}, names);
    DCHECK(r3.ranked.empty() && !r3.notes.empty());
    json::Value j = observe::toJson(r);
    DCHECK(j.get("candidates")->items.size() >= 1 && !j.text("caution").empty());
}

} // namespace

int runDiscoveryTests() {
    verifyTests();
    roleTests();
    rankTests();
    mappingTests();
    observeTests();
    std::printf("discovery: %s\n", g_fail ? "FAILED" : "all checks passed");
    return g_fail;
}
