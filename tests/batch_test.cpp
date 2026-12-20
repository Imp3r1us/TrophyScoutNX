// Unit tests of the PC batch pipeline (pc/): statuses, report format, discovery, providers, save diffs, list checks,
// stage registry and dispatch. Synthetic inputs only. Run by tests/run.sh: batch_test <temp dir> <test.nso>.
#include "batch.h"
#include "report.h"
#include "saves.h"
#include "stages.h"

#include <cstdio>
#include <cstring>
#include <string>

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

using namespace scout;

static bool contains(const std::vector<std::string>& v, const std::string& part) {
    for (const auto& s : v) {
        if (s.find(part) != std::string::npos) return true;
    }
    return false;
}

static const SaveField* field(const std::vector<SaveField>& v, const std::string& loc) {
    for (const auto& f : v) {
        if (f.location == loc) return &f;
    }
    return nullptr;
}

static void testStatuses() {
    Candidate c;
    std::string why;
    // generated needs something found first
    CHECK(!addStatus(c, Status::Generated, {Basis::Generated, "draft", "x"}, why));
    CHECK(addStatus(c, Status::InternalIdentifierFound, {Basis::Observed, "string", "main+0x10"}, why));
    // validated_on_switch needs generated, and a validation record
    CHECK(!addStatus(c, Status::ValidatedOnSwitch, {Basis::Validated, "test", "v"}, why));
    CHECK(why.find("generated") != std::string::npos);
    CHECK(!addStatus(c, Status::Generated, {Basis::Heuristic, "draft", "x"}, why));   // wrong basis
    CHECK(addStatus(c, Status::Generated, {Basis::Generated, "draft", "x"}, why));
    CHECK(!addStatus(c, Status::ValidatedOnSwitch, {Basis::Heuristic, "looks right", "v"}, why));
    CHECK(addStatus(c, Status::ValidatedOnSwitch, {Basis::Validated, "switch test", "v"}, why));
    // a hook candidate is never "validated" by itself
    CHECK(!addStatus(c, Status::CandidateHookFound, {Basis::Validated, "hook", "x"}, why));
    // set semantics, canonical order
    CHECK(addStatus(c, Status::InternalIdentifierFound, {Basis::Observed, "again", "y"}, why));
    CHECK(c.statuses.size() == 3);
    CHECK(c.statuses[0] == Status::InternalIdentifierFound && c.statuses[2] == Status::ValidatedOnSwitch);
    Status s;
    CHECK(statusFromName("candidate_save_field_found", s) && s == Status::CandidateSaveFieldFound);
    CHECK(!statusFromName("works", s));
    CHECK(normKey("ACH_Boss-Rush") == "bossrush");
    CHECK(normKey("TROPHY_GOLD") == "gold");

    std::vector<ValidationRecord> recs;
    CHECK(parseValidation("# c\nswitch | ACH_X | pass | 2026-01-01 | earned it, - check showed bit 3\n", recs, why));
    CHECK(recs.size() == 1 && recs[0].kind == "switch" && recs[0].procedure.find("bit 3") != std::string::npos);
    recs.clear();
    CHECK(!parseValidation("console | ACH_X | pass | d | p\n", recs, why));
    CHECK(!parseValidation("switch | ACH_X | maybe | d | p\n", recs, why));
    CHECK(!parseValidation("switch | ACH_X | pass\n", recs, why));
}

static void testReportFormat() {
    Report r;
    r.game.set("title_id", jstr("0100000000001000"));
    r.game.set("identified_by", json::Value::array());
    r.game.set("inputs", json::Value::object());
    r.engine.set("confidence", jstr("none"));
    std::string why;
    Candidate& c = r.candidate("ACH_ONE", "One");
    addStatus(c, Status::InternalIdentifierFound, {Basis::Observed, "string", "main+0x10"}, why);
    CHECK(&r.candidate("ach_one") == &c);          // same normalized key
    CHECK(&r.candidate("", "One") == &c);          // by name
    r.stages.push_back({"main", 1, StageState::Completed, "ok"});
    r.recommendations.push_back({3, "Look", "because", {"main+0x10"}, {}});
    std::vector<std::string> p;
    CHECK(validate(toJson(r), p));
    for (const auto& x : p) std::printf("  %s\n", x.c_str());

    // Broken reports are refused, with the reason.
    json::Value j = toJson(r);
    j.get("achievements")->items[0].get("statuses")->items.push_back(jstr("works"));
    p.clear();
    CHECK(!validate(j, p) && contains(p, "unknown status"));
    j = toJson(r);
    j.get("achievements")->items[0].get("statuses")->items.push_back(jstr("validated_on_switch"));
    p.clear();
    CHECK(!validate(j, p) && contains(p, "without a passing switch validation record"));
    j = toJson(r);
    j.get("recommendations")->items[0].set("evidence", json::Value::array());
    p.clear();
    CHECK(!validate(j, p) && contains(p, "needs evidence or a missing prerequisite"));
    j = toJson(r);
    j.get("stages")->items[0].set("state", jstr("skipped"));
    j.get("stages")->items[0].set("reason", jstr(""));
    p.clear();
    CHECK(!validate(j, p) && contains(p, "without a reason"));
    j = toJson(r);
    j.erase("game");
    p.clear();
    CHECK(!validate(j, p) && contains(p, "missing \"game\""));
    // Validated with a matching record: accepted.
    addStatus(c, Status::Generated, {Basis::Generated, "draft", "d"}, why);
    addStatus(c, Status::ValidatedOnSwitch, {Basis::Validated, "t", "v"}, why);
    r.validation.push_back({"switch", "ACH_ONE", "pass", "2026-01-01", "earned in-game"});
    p.clear();
    CHECK(validate(toJson(r), p));
    CHECK(toText(r).find("validated_on_switch") != std::string::npos);
}

static void testDiscovery(const std::string& dir, const std::string& nso) {
    const std::string in = dir + "/disc";
    std::string bytes;
    CHECK(readFile(nso, bytes));
    CHECK(writeFile(in + "/0100000000001000/main_copy.nso", bytes));
    CHECK(writeFile(in + "/0100000000001000/info.txt", "title: Disc Game\nsteam_appid: 77\nversion: 2.0\n"));
    CHECK(writeFile(in + "/notatid/exefs/main", bytes));                 // identified by build id
    CHECK(writeFile(in + "/0100000000002000/main", "\x7f" "ELF....................."));
    CHECK(writeFile(in + "/0100000000003000/readme.txt", "nothing"));
    CHECK(writeFile(in + "/0100000000004000/main.nca", std::string(4096, 'x')));
    // NACP: title in the first language, version, save owner id
    std::string nacp(0x4000, '\0');
    std::memcpy(&nacp[0], "Nacp Title", 10);
    std::memcpy(&nacp[0x3060], "1.2.3", 5);
    const unsigned long long owner = 0x0100000000005000ull;
    std::memcpy(&nacp[0x3078], &owner, 8);
    CHECK(writeFile(in + "/game5/control.nacp", nacp));
    CHECK(writeFile(in + "/game5/main", bytes));

    std::vector<std::string> w;
    DiscoverOptions o;
    o.input = in;
    const auto games = discover(o, w);
    CHECK(games.size() == 6);
    const GameInput* g1 = nullptr;
    const GameInput* g5 = nullptr;
    const GameInput* nt = nullptr;
    for (const auto& g : games) {
        if (g.id == "0100000000001000") g1 = &g;
        if (g.id == "0100000000005000") g5 = &g;
        if (g.folder == "notatid") nt = &g;
        if (g.folder == "0100000000002000") CHECK(!g.eligible && g.main_format == "elf");
        if (g.folder == "0100000000003000") CHECK(!g.eligible && g.main_format == "missing");
    }
    CHECK(g1 && g1->eligible && g1->title == "Disc Game" && g1->steam_appid == "77" && g1->version == "2.0");
    CHECK(g1 && g1->build_id.compare(0, 16, "0001020304050607") == 0);
    CHECK(g5 && g5->title == "Nacp Title" && g5->version == "1.2.3" && g5->folder == "game5");
    CHECK(nt && nt->id == "BUILD-0001020304050607" && nt->eligible);
    CHECK(mainFormat(in + "/0100000000004000/main.nca") == "nca");

    // Filters and fingerprints: a changed input changes the fingerprint, so the game is re-analyzed.
    CHECK(matchesFilter(*g1, {"disc"}) && matchesFilter(*g1, {"1000"}) && !matchesFilter(*g1, {"zzz"}));
    const std::string f1 = fingerprint(*g1, {}, "v1");
    CHECK(f1 == fingerprint(*g1, {}, "v1"));
    CHECK(f1 != fingerprint(*g1, {}, "v2"));   // tool version
    CHECK(writeFile(in + "/0100000000001000/info.txt", "title: Disc Game\nsteam_appid: 77\nversion: 2.1\n"));
    CHECK(f1 != fingerprint(*g1, {}, "v1"));
}

static void testProviders(const std::string& dir) {
    const std::string lists = dir + "/lists";
    writeFile(lists + "/0100000000001000.txt", "# source: Steam 1 Game\n# url: https://example.invalid/1\n# retrieved: 2026-01-01T00:00:00Z\n"
                                               "ACH_ONE | One | first\nACH_TWO | Two | second\n");
    writeFile(lists + "/ps4.txt", "# source: PS4\n# tid: 0100000000001000\nOne | first, PS4 wording\nPlatinum | all\n");
    writeFile(lists + "/title_a.txt", "# source: Steam 2 Same Title\n# title: Same Title\n# appid: 2\nACH_X | X | x\nACH_Y | Y | y\nACH_Z | Z | z\n");
    writeFile(lists + "/title_b.txt", "# source: Steam 3 Same Title\n# title: Same Title\n# appid: 3\nACH_X | X | x\nACH_Y | Y | y\nACH_Z | Z | z\n");
    writeFile(lists + "/wrong.txt", "# tid: 0100000000009000\n# title: Game\nACH_ONE | One | x\n");

    GameInput g;
    g.title_id = "0100000000001000";
    g.title = "Game";
    ListsDirProvider p(lists);
    auto r = resolveLists(g, {&p}, {"ACH_ONE"}, "");
    size_t accepted = 0;
    for (const auto& s : r.sources) {
        accepted += s.status == "accepted";
        if (s.path.find("wrong.txt") != std::string::npos) CHECK(s.status == "rejected");
        if (s.path.find("0100000000001000.txt") != std::string::npos) {
            CHECK(s.url == "https://example.invalid/1" && s.retrieved == "2026-01-01T00:00:00Z");
            CHECK(s.id_overlap == 1);
        }
    }
    CHECK(accepted == 2);
    // Deduplicated: "One" from both lists once, both sources kept; Two and Platinum once each.
    CHECK(r.merged.size() == 3);
    for (const auto& m : r.merged) {
        if (m.entry.name == "One") {
            CHECK(m.sources.size() == 2 && m.originals.size() == 2);
            CHECK(m.entry.id == "ACH_ONE" && m.entry.desc == "first");   // original text kept, first source's
            CHECK(m.originals[1].desc == "first, PS4 wording");
        }
    }

    // Title only: two lists of different games, both corroborated by ids -> ambiguous, none used.
    GameInput t;
    t.title = "Same Title";
    r = resolveLists(t, {&p}, {"ACH_X", "ACH_Y", "ACH_Z"}, "");
    size_t amb = 0;
    for (const auto& s : r.sources) amb += s.status == "ambiguous";
    CHECK(amb == 2 && r.merged.empty());
    // Title only, without corroborating ids: rejected.
    r = resolveLists(t, {&p}, {}, "");
    for (const auto& s : r.sources) CHECK(s.status == "rejected");
    // No list at all: an empty resolution, not an error.
    GameInput none;
    none.title_id = "0100000000007000";
    r = resolveLists(none, {&p}, {}, "");
    CHECK(r.sources.empty() && r.combined.entries.empty());
    // Cache with provenance.
    resolveLists(g, {&p}, {"ACH_ONE"}, dir + "/cache");
    std::string prov;
    CHECK(readFile(dir + "/cache/provenance.json", prov) && prov.find("example.invalid") != std::string::npos);
}

static void testSaves() {
    std::string lim;
    CHECK(detectFormat(std::string("\x1f\x8b\x08\x00", 4) + "xxxx", lim) == "gzip" && lim.find("decompress") != std::string::npos);
    CHECK(detectFormat(std::string("\x78\x9c", 2) + "abc", lim) == "zlib");
    CHECK(detectFormat("{\"a\": 1}", lim) == "json");
    CHECK(detectFormat("level=3\nname=Hero\n", lim) == "text");
    CHECK(detectFormat("GVAS" + std::string(60, '\0'), lim) == "gvas");
    std::string rnd;
    unsigned x = 12345;
    for (int i = 0; i < 4096; ++i) {
        x = x * 1103515245u + 12345u;
        rnd += static_cast<char>(x >> 16);
    }
    CHECK(detectFormat(rnd, lim) == "high_entropy" && lim.find("encrypted") != std::string::npos);
    CHECK(detectFormat(std::string(100, '\0') + "\x01\x02", lim) == "binary");
    CHECK(detectFormat("", lim) == "empty");

    // Binary: a flag, a big-endian counter, a timestamp, a bitfield.
    auto slot = [](int flag, unsigned kills, unsigned stamp, int bits) {
        std::string b(64, '\0');
        b[0x10] = static_cast<char>(flag);
        b[0x20] = static_cast<char>(kills >> 24);
        b[0x21] = static_cast<char>(kills >> 16);
        b[0x22] = static_cast<char>(kills >> 8);
        b[0x23] = static_cast<char>(kills);
        std::memcpy(&b[0x30], &stamp, 4);
        b[0x38] = static_cast<char>(bits);
        return b;
    };
    const auto f = diffBinary("slot.bin", {slot(0, 7, 1765000000, 1), slot(1, 8, 1765003000, 3), slot(1, 9, 1765006000, 3)});
    const SaveField* flag = field(f, "0x0010");
    const SaveField* kills = field(f, "0x0020");
    const SaveField* stamp = field(f, "0x0030");
    const SaveField* bits = field(f, "0x0038");
    CHECK(flag && flag->category == "boolean_flag" && flag->type == "u8" && flag->changed == 1 && flag->transitions == 2);
    CHECK(kills && kills->endianness == "big" && kills->category == "counter" && kills->values.back() == "9");
    CHECK(stamp && stamp->category == "timestamp_like" && stamp->noise);
    CHECK(bits && bits->category == "bitfield");
    CHECK(flag && !flag->context.empty());

    // Keyed (JSON): changed keys only, playtime as noise.
    const auto k = diffKeyed("s.json", {"{\"a\":{\"boss\":false,\"t\":1.5},\"n\":\"x\"}", "{\"a\":{\"boss\":true,\"t\":9.25},\"n\":\"x\"}"}, true);
    CHECK(k.size() == 2);
    const SaveField* boss = field(k, "a.boss");
    const SaveField* t = field(k, "a.t");
    CHECK(boss && boss->category == "boolean_flag");
    CHECK(t && t->category == "playtime_like" && t->noise);
}

static void testListChecks() {
    std::vector<std::string> e, w;
    CHECK(checkTrophyList("{\"title_id\":\"0100000000001000\",\"name\":\"G\",\"reader\":\"json\",\"achievements\":["
                          "{\"id\":\"a\",\"name\":\"A\",\"rule\":{\"type\":\"count\",\"path\":\"A\",\"target\":1}},"
                          "{\"id\":\"b\",\"name\":\"B\",\"rule\":{\"type\":\"memory\",\"value_type\":\"u8\",\"cmp\":\"&\",\"target\":\"0x1\","
                          "\"builds\":{\"0011223344556677\":\"main+10\"}}}]}",
                          e, w));
    CHECK(e.empty());
    e.clear();
    CHECK(!checkTrophyList("{\"title_id\":\"0100000000001000\",\"name\":\"G\",\"achievements\":["
                           "{\"id\":\"a\",\"name\":\"A\"},{\"id\":\"a\",\"name\":\"A2\"}]}",
                           e, w));
    CHECK(contains(e, "duplicate id"));
    e.clear();
    CHECK(!checkTrophyList("{\"title_id\":\"x\",\"name\":\"G\",\"achievements\":[{\"id\":\"a\",\"name\":\"A\",\"rule\":{\"type\":\"memory\"}}]}", e, w));
    CHECK(contains(e, "memory rule without builds"));
    e.clear();
    w.clear();
    CHECK(checkTrophyList("{\"title_id\":\"0100000000001000\",\"name\":\"G\",\"achievements\":[{\"id\":\"a\",\"name\":\"A\",\"rule\":{\"type\":\"flag\"}}]}", e, w));
    CHECK(contains(w, "isn't generated by this repo"));
    e.clear();
    CHECK(!checkTrophyList("{not json", e, w) && contains(e, "not JSON"));
}

static void testRegistry() {
    const auto& reg = registry();
    std::vector<std::string> names;
    for (const auto& s : reg) names.push_back(s.name);
    // Order: discovery stages, then candidates, then the draft, validation records and recommendations last.
    CHECK(names.front() == "main" && names.back() == "recommend");
    size_t cand = 0, draft = 0, hook = 0, val = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i] == "candidates") cand = i;
        if (names[i] == "draft") draft = i;
        if (names[i] == "hook") hook = i;
        if (names[i] == "validation") val = i;
    }
    CHECK(hook < cand && cand < draft && draft < val);
    CHECK(toolVersion().find("hook:3") != std::string::npos);

    // Dispatch by engine: each analyzer applies only to its engine; missing inputs are named.
    GameInput g;
    g.eligible = true;
    BatchOptions o;
    Report r;
    Context c(g, o, r);
    c.main_ok = true;
    c.a.engines = {"GameMaker"};
    auto pre = [&](const char* name) {
        for (const auto& s : reg) {
            if (std::string(s.name) == name) return s.prerequisite(c);
        }
        return std::string("?");
    };
    CHECK(pre("gamemaker_events").empty());
    CHECK(pre("unreal_reflection").compare(0, 4, "n/a:") == 0);
    CHECK(pre("unity_il2cpp").compare(0, 4, "n/a:") == 0);
    CHECK(pre("save_snapshots").compare(0, 8, "missing:") == 0);
    CHECK(pre("romfs").compare(0, 8, "missing:") == 0);
    c.a.engines = {"Unity (il2cpp)"};
    CHECK(pre("unity_il2cpp").find("missing: global-metadata.dat") == 0);   // Unity without metadata: say what's missing
    CHECK(pre("gamemaker_events").compare(0, 4, "n/a:") == 0);
    o.hooks = false;
    CHECK(pre("hook") == "n/a: --no-hooks");
    g.eligible = false;
    g.why_not = "no main";
    CHECK(pre("main") == "missing: no main");
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "/tmp";
    const std::string nso = argc > 2 ? argv[2] : dir + "/test.nso";
    testStatuses();
    testReportFormat();
    testDiscovery(dir, nso);
    testProviders(dir);
    testSaves();
    testListChecks();
    testRegistry();
    std::printf(failures ? "batch unit tests: %d FAILURE(S)\n" : "batch unit tests: all checks passed\n", failures);
    return failures ? 1 : 0;
}
