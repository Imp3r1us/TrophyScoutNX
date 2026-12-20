#include "memscreen.h"

#include "applog.h"
#include "dmnt.h"
#include "memsearch.h"
#include "ui.h"

#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace memscreen {

namespace {

using memsearch::Op;
using memsearch::Type;

enum class Mode { Menu, Number, Cands, Chains, Achs, Rule, Message };

// What the menu's lines do.
enum class Item { Type, Tolerance, Scope, Known, Unknown, Equal, NotEqual, Less, Greater, Increased, IncreasedBy, Decreased,
                  DecreasedBy, Changed, Unchanged, BitFlip, Cands, Depth, MaxOffset, Chains, Reset };

// The rule page's lines (after picking the achievement).
enum class RuleItem { Compare, Change, Target, Max, Write };
constexpr RuleItem kRuleItems[] = {RuleItem::Compare, RuleItem::Change, RuleItem::Target, RuleItem::Max, RuleItem::Write};

// What a number typed in the picker is for.
enum class Ask { None, KnownValue, Refine, ChainsValue, Target, Max };

struct Screen {
    dmnt::CheatProcessMetadata meta = {};
    memsearch::Bases bases;
    std::vector<memsearch::Region> regions;   // every data region of the game, by kind
    std::string tid, build, game, dir;
    memsearch::State st;
    bool have_state = false;
    bool stale = false;                       // the saved search is from another game process / version

    Type type = Type::U32;
    double eps = memsearch::kDefaultEps;   // floats: the tolerance of a new search and of the refinements
    int scope = 3;
    memsearch::PointerOptions po;

    Mode mode = Mode::Menu, back = Mode::Menu;
    std::vector<Item> items;
    size_t sel = 0;
    std::string msg;

    // number picker
    Ask ask = Ask::None;
    Op ask_op = Op::Equal;                // Ask::Refine's step
    Type ask_type = Type::U32;
    std::string ask_title;
    u64 number = 0;                       // the digits; the last `frac` of them are after the point
    bool neg = false, allow_neg = false;
    int digits = 10, cursor = 9, frac = 0;
    u64 number_max = 0xFFFFFFFFull;

    std::vector<memsearch::Cand> cands;   // the first ones of the candidates file
    size_t cand_sel = 0;
    std::vector<std::string> chains;      // saved pointer paths (text)
    Type chains_type = Type::U32;
    size_t chain_sel = 0;

    std::vector<memsearch::Achievement> achs;
    size_t ach_sel = 0;
    std::string rule_address;             // the address the rule being made reads
    bool rule_pointer = false;
    Type rule_type = Type::U32;
    memsearch::RuleSpec rule;             // the rule page's choices
    bool rule_max_auto = true;            // max follows suggestedMax until one is typed
    size_t rule_sel = 0;

    std::vector<std::string> message;     // Message mode's lines
    size_t keywords = 0;
    bool applet = false;
};

Screen* g = nullptr;

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof(b), f, ap);
    va_end(ap);
    return b;
}

std::string readText(const std::string& path) {
    std::string s;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return s;
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof(b), fp)) > 0;) s.append(b, n);
    std::fclose(fp);
    return s;
}

bool writeText(const std::string& path, const std::string& s) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const bool ok = std::fwrite(s.data(), 1, s.size(), fp) == s.size();
    return std::fclose(fp) == 0 && ok;
}

memsearch::Reader reader() {
    return [](u64 a, void* out, size_t n) { return R_SUCCEEDED(dmnt::readMemory(a, out, n)); };
}

std::string statePath() { return g->dir + "/state.txt"; }
std::string candsPath() { return g->dir + "/cands.bin"; }
std::string snapPath() { return g->dir + "/snap.bin"; }
std::string newPath() { return g->dir + "/cands.new"; }
std::string chainsPath() { return g->dir + "/chains.txt"; }

const char* scopeName(int s) { return s == 1 ? "main only (static data, quick)" : s == 2 ? "heap only" : "main + heap"; }

void loadChains() {
    g->chains.clear();
    g->chains_type = Type::U32;
    const std::string t = readText(chainsPath());
    size_t pos = 0;
    while (pos < t.size()) {
        size_t nl = t.find('\n', pos);
        if (nl == std::string::npos) nl = t.size();
        std::string l = t.substr(pos, nl - pos);
        pos = nl + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("# type=", 0) == 0) {
            memsearch::parseType(l.substr(7), g->chains_type);
        } else if (l.rfind("# width=", 0) == 0) {   // saved before typed searches
            const int w = std::atoi(l.c_str() + 8);
            g->chains_type = w == 1 ? Type::U8 : w == 2 ? Type::U16 : Type::U32;
        } else if (!l.empty() && l[0] != '#') {
            g->chains.push_back(l);
        }
    }
}

bool saveChains() {
    std::string t = fmt("# TrophyScout pointer paths for %s, build %s\n# type=%s\n", g->tid.c_str(), g->build.c_str(),
                        memsearch::typeName(g->chains_type));
    for (const auto& c : g->chains) t += c + "\n";
    return writeText(chainsPath(), t);
}

void saveState() {
    if (!writeText(statePath(), memsearch::writeState(g->st))) g->msg = "Couldn't save the search in " + statePath();
}

void loadCands() {
    g->cands.clear();
    g->cand_sel = 0;
    if (g->have_state && !g->st.snapshot && g->st.step > 0) g->cands = memsearch::readCands(candsPath(), g->st.type, 0, 500);
}

void buildMenu() {
    auto& it = g->items;
    it.clear();
    it.push_back(Item::Type);
    if (memsearch::isFloat(g->type) || (g->have_state && memsearch::isFloat(g->st.type))) it.push_back(Item::Tolerance);
    it.push_back(Item::Scope);
    it.push_back(Item::Known);
    it.push_back(Item::Unknown);
    if (g->have_state && g->st.step > 0 && !g->stale) {
        for (Item i : {Item::Equal, Item::NotEqual, Item::Less, Item::Greater, Item::Increased, Item::IncreasedBy,
                       Item::Decreased, Item::DecreasedBy, Item::Changed, Item::Unchanged}) {
            it.push_back(i);
        }
        if (!memsearch::isFloat(g->st.type)) it.push_back(Item::BitFlip);
        if (!g->st.snapshot) it.push_back(Item::Cands);
    }
    it.push_back(Item::Depth);
    it.push_back(Item::MaxOffset);
    if (!g->chains.empty()) it.push_back(Item::Chains);
    if (g->have_state) it.push_back(Item::Reset);
    if (g->sel >= it.size()) g->sel = 0;
}

const char* typeHint(Type t) {
    switch (t) {
        case Type::U8: return "flags, small counts";
        case Type::U16: return "counts up to 65535";
        case Type::U32: return "most counters";
        case Type::S32: return "can go below 0";
        case Type::F32: return "decimals: timers, health, %";
        case Type::F64: return "decimals, double precision";
    }
    return "";
}

std::string itemText(Item i) {
    switch (i) {
        case Item::Type: return std::string("Type for a new search : < ") + memsearch::typeName(g->type) + " >  " + typeHint(g->type);
        case Item::Tolerance:
            return "Float tolerance       : < +/- " + memsearch::numberText(g->eps, Type::F64) + " >  (equal, changed, by N)";
        case Item::Scope: return std::string("Where to search       : < ") + scopeName(g->scope) + " >";
        case Item::Known: return "New search: a value I can see (gallery items, money...)";
        case Item::Unknown: return "New search: unknown value (snapshot of the memory)";
        case Item::Equal: return "Refine: now equal to...";
        case Item::NotEqual: return "Refine: now not equal to...";
        case Item::Less: return "Refine: now below...";
        case Item::Greater: return "Refine: now above...";
        case Item::Increased: return "Refine: increased";
        case Item::IncreasedBy: return "Refine: increased by...";
        case Item::Decreased: return "Refine: decreased";
        case Item::DecreasedBy: return "Refine: decreased by...";
        case Item::Changed: return "Refine: changed";
        case Item::Unchanged: return "Refine: unchanged (do nothing in the game first)";
        case Item::BitFlip: return "Refine: a flag flipped (was 0 and isn't, or exact bits)";
        case Item::Cands: return fmt("Candidates (%llu): make a rule, find a pointer path", static_cast<unsigned long long>(g->st.count));
        case Item::Depth: return fmt("Pointer search depth  : < %d pointer(s) >", g->po.depth);
        case Item::MaxOffset: return fmt("Pointer max offset    : < 0x%llX >", static_cast<unsigned long long>(g->po.max_offset));
        case Item::Chains: return fmt("Pointer paths found (%zu): check, make a rule", g->chains.size());
        case Item::Reset: return "Delete this search";
    }
    return "?";
}

void showMessage(const std::vector<std::string>& lines, Mode back) {
    g->message = lines;
    g->back = back;
    g->mode = Mode::Message;
}

double pickerScale() { return g->frac ? 1000.0 : 1.0; }

void setNumber(double v) {
    if (!std::isfinite(v)) v = 0;
    g->neg = g->allow_neg && v < 0;
    const double m = static_cast<double>(std::llround(std::fabs(v) * pickerScale()));
    g->number = std::min<u64>(static_cast<u64>(std::max(0.0, m)), g->number_max);
}

double numberValue() {
    const double v = static_cast<double>(g->number) / pickerScale();
    return g->neg ? -v : v;
}

// The picker: integers digit by digit, floats with 3 decimals, a sign for s32 and floats (unless non_negative).
void askNumber(Ask a, const std::string& title, double initial, Type t, bool non_negative = false) {
    g->ask = a;
    g->ask_type = t;
    g->ask_title = title;
    const bool fl = memsearch::isFloat(t);
    g->frac = fl ? 3 : 0;
    g->allow_neg = memsearch::isSigned(t) && !non_negative;
    g->digits = t == Type::U8 ? 3 : t == Type::U16 ? 5 : fl ? 12 : 10;
    g->number_max = static_cast<u64>(std::llround(memsearch::typeMax(t) * pickerScale()));
    setNumber(initial);
    g->cursor = g->digits - 1 - g->frac;   // the units
    g->back = g->mode;
    g->mode = Mode::Number;
}

void askRefine(Op op, const std::string& title, double initial, bool non_negative = false) {
    askNumber(Ask::Refine, title, initial, g->st.type, non_negative);
    g->ask_op = op;
}

// "+0000012.500"
std::string pickerText() {
    char b[32];
    std::snprintf(b, sizeof(b), "%0*llu", g->digits, static_cast<unsigned long long>(g->number));
    std::string d = b;
    if (g->frac) d.insert(d.size() - static_cast<size_t>(g->frac), ".");
    return (g->allow_neg ? std::string(g->neg ? "-" : "+") : std::string()) + d;
}

// Keyboard text: "12", "-3.5", "0x10".
bool parseTyped(const std::string& text, double& v) {
    std::string t;
    for (char c : text) {
        if (c != ' ' && c != ',') t += c;
    }
    if (t.empty()) return false;
    char* end = nullptr;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) v = static_cast<double>(std::strtoull(t.c_str() + 2, &end, 16));
    else v = std::strtod(t.c_str(), &end);
    return end && *end == 0 && std::isfinite(v);
}

void progressScreen(const std::string& what, const std::string& detail, double p) {
    ui::renderStageProgress(g->game + " [" + g->tid + "]", 1, 1, what, detail, p, g->keywords, g->applet);
}

// Throttled: redrawing the console on every MB would slow the search down.
memsearch::Progress progressFor(const std::string& what, const std::string& detail) {
    return [what, detail](double p) {
        static u64 last = 0;
        const u64 now = armGetSystemTick();
        if (p < 1 && now - last < armGetSystemTickFreq() / 4) return;
        last = now;
        progressScreen(what, detail, p);
    };
}

void newSearch(bool known, double value) {
    const std::vector<memsearch::Region> rs = memsearch::inScope(g->regions, g->scope);
    if (rs.empty()) {
        g->msg = "No memory to search there.";
        return;
    }
    u64 bytes = 0;
    for (const auto& r : rs) bytes += r.size;
    memsearch::State s;
    s.tid = g->tid;
    s.build = g->build;
    s.pid = g->meta.process_id;
    s.type = g->type;
    s.eps = memsearch::isFloat(g->type) ? g->eps : 0;
    s.scope = g->scope;
    s.bases = g->bases;
    s.regions = rs;
    std::remove(candsPath().c_str());
    std::remove(snapPath().c_str());
    std::string why;
    u64 n = 0;
    bool ok;
    const char* tn = memsearch::typeName(g->type);
    const std::string detail = fmt("%s, %s: %llu MB", tn, scopeName(g->scope), static_cast<unsigned long long>(bytes >> 20));
    const std::string vt = memsearch::numberText(value, g->type) +
                           (s.eps > 0 ? " +/- " + memsearch::numberText(s.eps, Type::F64) : std::string());
    if (known) {
        ok = memsearch::searchKnown(rs, reader(), g->type, value, s.eps, candsPath(), n, why,
                                    progressFor("Searching for " + vt, detail));
        s.history.push_back(fmt("%s equal to %s: %llu", tn, vt.c_str(), static_cast<unsigned long long>(n)));
    } else {
        ok = memsearch::snapshot(rs, reader(), g->type, snapPath(), n, why, progressFor("Copying the memory to the SD card", detail));
        s.snapshot = true;
        s.history.push_back(fmt("%s unknown value: snapshot of %llu MB", tn, static_cast<unsigned long long>(bytes >> 20)));
    }
    if (!ok) {
        std::remove(candsPath().c_str());
        std::remove(snapPath().c_str());
        std::remove(statePath().c_str());
        g->have_state = false;
        g->msg = "Search failed: " + why;
        applog::write("memsearch: %s", g->msg.c_str());
        return;
    }
    s.step = 1;
    s.count = n;
    g->st = s;
    g->have_state = true;
    g->stale = false;
    saveState();
    loadCands();
    applog::write("memsearch %s: %s", g->tid.c_str(), s.history.back().c_str());
    g->msg = known ? fmt("%llu candidate(s). Go back to the game, change the value, open TrophyScout again and refine.",
                         static_cast<unsigned long long>(n))
                   : "Snapshot taken. Go back to the game, make the value change (or not), then refine: increased, changed...";
}

void doRefine(Op op, double arg) {
    const std::string in = g->st.snapshot ? snapPath() : candsPath();
    u64 n = 0;
    std::string why;
    if (memsearch::isFloat(g->st.type)) g->st.eps = g->eps;
    std::string what = memsearch::opName(op);
    if (op == Op::BitFlip) what += arg > 0 ? fmt(" (bits 0x%llX)", static_cast<unsigned long long>(arg)) : " (0 to not 0)";
    else if (memsearch::opTakesValue(op)) what += " " + memsearch::numberText(arg, g->st.type);
    if (!memsearch::refine(g->st, in, reader(), op, arg, newPath(), n, why,
                           progressFor("Keeping values " + what, fmt("step %u, %llu before", g->st.step + 1, static_cast<unsigned long long>(g->st.count))))) {
        g->msg = "Refine failed: " + why;
        applog::write("memsearch: %s", g->msg.c_str());
        return;
    }
    std::remove(candsPath().c_str());
    if (std::rename(newPath().c_str(), candsPath().c_str()) != 0) {
        g->msg = "Couldn't rename " + newPath();
        return;
    }
    if (g->st.snapshot) std::remove(snapPath().c_str());
    g->st.snapshot = false;
    g->st.count = n;
    ++g->st.step;
    g->st.history.push_back(fmt("%s: %llu", what.c_str(), static_cast<unsigned long long>(n)));
    saveState();
    loadCands();
    applog::write("memsearch %s: %s", g->tid.c_str(), g->st.history.back().c_str());
    g->msg = n == 0 ? std::string("No candidate left: the value may be stored differently (s32, f32, f64...). Start again.")
             : n <= 20 ? fmt("%llu left: see Candidates.", static_cast<unsigned long long>(n))
                       : fmt("%llu left. Back to the game, change it again, refine again.", static_cast<unsigned long long>(n));
}

void startRule(const std::string& address, bool pointer, Type t) {
    const std::string tnx = readText("sdmc:/switch/TrophyNX/games/" + g->tid + ".json");
    const std::string ref = readText(std::string(selector::kListsDir) + "/" + g->tid + ".txt");
    g->achs = memsearch::achievementsFor(tnx, ref);
    if (g->achs.empty()) {
        showMessage({"No achievement list for " + g->tid + ".",
                     "",
                     "Press B, B to the game list, select the game and press R: TrophyScout fetches its Steam list",
                     "(or put a list in " + std::string(selector::kListsDir) + "/" + g->tid + ".txt). Then come back here."},
                    g->mode);
        return;
    }
    g->rule_address = address;
    g->rule_pointer = pointer;
    g->rule_type = t;
    g->ach_sel = 0;
    g->back = g->mode;
    g->mode = Mode::Achs;
}

// A pointer or heap value read during a loading screen can be anything: a ceiling keeps it from unlocking.
bool ruleMayMove() { return g->rule_pointer || g->rule_address.rfind("heap+", 0) == 0; }

void refreshMax() {
    if (g->rule_max_auto) g->rule.max = memsearch::suggestedMax(g->rule.type, g->rule.cmp, g->rule.target, ruleMayMove());
}

bool cmpAllowed(const std::string& c) {
    if (memsearch::isFloat(g->rule.type) && (c == "==" || c == "!=" || c == "&")) return false;
    return !(c == "&" && g->rule.change == "increase");
}

bool isPowerOf2(double v) {
    const u64 m = static_cast<u64>(v);
    return v >= 1 && static_cast<double>(m) == v && (m & (m - 1)) == 0;
}

// The achievement is picked: the rule page, with ">= the number in its description" to start from.
void beginRule() {
    const memsearch::Achievement& a = g->achs[g->ach_sel];
    memsearch::RuleSpec& r = g->rule;
    r = memsearch::RuleSpec();
    r.address = g->rule_address;
    r.type = g->rule_type;
    r.build = g->build;
    r.target = memsearch::targetFromText(a.desc + " " + a.name);
    g->rule_max_auto = true;
    refreshMax();
    g->rule_sel = 0;
    g->mode = Mode::Rule;
}

std::string ruleItemText(RuleItem i) {
    const memsearch::RuleSpec& r = g->rule;
    switch (i) {
        case RuleItem::Compare: {
            const char* what = r.cmp == ">=" ? "at least" : r.cmp == ">" ? "more than" : r.cmp == "<=" ? "at most"
                             : r.cmp == "<" ? "less than" : r.cmp == "==" ? "exactly" : r.cmp == "!=" ? "anything but"
                             : "has one of these bits (a flag)";
            return "Unlocks when the value is : < " + r.cmp + " >  " + what;
        }
        case RuleItem::Change:
            return std::string("When                      : < ") +
                   (r.change == "becomes" ? "once it becomes true (not already true at start)"
                    : r.change == "increase" ? "its rise this session (target = how much)" : "whenever it holds") + " >";
        case RuleItem::Target:
            if (r.cmp == "&") {
                return fmt("Bit mask                  : 0x%llX   (A: change; 1 = bit 0, 2 = bit 1, 4 = bit 2...)",
                           static_cast<unsigned long long>(r.target));
            }
            return "Target                    : " + memsearch::numberText(r.target, r.type) + "   (A: change)";
        case RuleItem::Max:
            return "Ignore values above       : < " +
                   (r.max > 0 ? memsearch::numberText(r.max, r.type) : std::string("no limit")) + " >" +
                   (g->rule_max_auto ? "  suggested" : "") + "  (A: type one)";
        case RuleItem::Write: return "Write the rule to TrophyNX's list";
    }
    return "?";
}

void writeRule() {
    const memsearch::Achievement& a = g->achs[g->ach_sel];
    const memsearch::RuleSpec& r = g->rule;
    std::string what, why;
    const bool ok = memsearch::writeRule("sdmc:", g->tid, g->game, a, r, what, why);
    applog::write("memsearch rule %s %s %s: %s", g->tid.c_str(), a.name.c_str(), memsearch::describe(r).c_str(),
                  ok ? what.c_str() : why.c_str());
    if (!ok) {
        showMessage({"Couldn't write the rule: " + why}, Mode::Rule);
        return;
    }
    std::vector<std::string> L = {what, "", "Rule: " + memsearch::describe(r),
                                  "for build " + r.build + " (this version of the game).", ""};
    if (!g->rule_pointer && r.address.rfind("heap+", 0) == 0) {
        L.push_back("heap+ addresses can move when the game restarts: if it stops working, find a pointer path");
        L.push_back("for it (Candidates, X) and make the rule again with the path.");
    }
    L.push_back("TrophyNX reads it once a second while the game runs (Atmosphere's cheats must be on);");
    L.push_back("restart the game or its module for TrophyNX to load the list again.");
    showMessage(L, Mode::Menu);
}

// The number typed in the picker.
void numberDone() {
    const double v = numberValue();
    g->mode = g->back;
    switch (g->ask) {
        case Ask::KnownValue: newSearch(true, v); break;
        case Ask::Refine: doRefine(g->ask_op, v); break;
        case Ask::ChainsValue: {
            std::vector<std::string> keep;
            for (const auto& t : g->chains) {
                memsearch::Chain c;
                u64 a = 0, cur = 0;
                if (memsearch::parseChain(t, c) && memsearch::resolve(c, g->bases, reader(), a) &&
                    memsearch::readValue(reader(), a, g->chains_type, cur) &&
                    memsearch::keep(Op::Equal, g->chains_type, cur, cur, v, g->eps)) {
                    keep.push_back(t);
                }
            }
            g->msg = fmt("%zu of %zu path(s) read %s now.", keep.size(), g->chains.size(),
                         memsearch::numberText(v, g->chains_type).c_str()) +
                     (keep.empty() ? " None left: none of them survived; search again." : "");
            g->chains = keep;
            g->chain_sel = 0;
            saveChains();
            if (g->chains.empty()) g->mode = Mode::Menu;
            break;
        }
        case Ask::Target:
            g->rule.target = v;
            refreshMax();
            break;
        case Ask::Max:
            g->rule.max = std::max(0.0, v);
            g->rule_max_auto = false;
            break;
        case Ask::None: break;
    }
    g->ask = Ask::None;
    buildMenu();
}

void pointerSearch(const memsearch::Cand& c) {
    if (g->bases.kindOf(c.addr) == memsearch::Kind::Main) {
        g->msg = "It's in main already (" + g->bases.text(c.addr) + "): no pointer needed, A makes the rule.";
        return;
    }
    // Every data region of main and the heap: the paths start in main's static data.
    std::vector<memsearch::Region> rs = memsearch::inScope(g->regions, 3);
    bool capped = false;
    const std::vector<memsearch::Chain> found =
        memsearch::pointerSearch(rs, g->bases, reader(), c.addr, g->po, capped,
                                 progressFor("Looking for pointer paths to " + g->bases.text(c.addr),
                                             fmt("depth %d, offsets up to 0x%llX", g->po.depth,
                                                 static_cast<unsigned long long>(g->po.max_offset))));
    applog::write("memsearch %s: pointer search for %s: %zu path(s)%s", g->tid.c_str(), g->bases.text(c.addr).c_str(),
                  found.size(), capped ? " (capped)" : "");
    if (found.empty()) {
        g->msg = "No pointer path found: try a bigger depth or max offset (menu).";
        return;
    }
    g->chains.clear();
    for (const auto& ch : found) g->chains.push_back(ch.text());
    g->chains_type = g->st.type;
    g->chain_sel = 0;
    saveChains();
    g->mode = Mode::Chains;
    g->msg = fmt("%zu path(s)%s. Restart the game, find the value on screen, then Y here keeps the paths that still "
                 "read it.", found.size(), capped ? " (some levels were capped)" : "");
    buildMenu();
}

// ---- input per mode

Step menuInput(u64 k, bool up, bool down) {
    if (k & HidNpadButton_B) return Step::Leave;
    if (up) {
        g->sel = g->sel ? g->sel - 1 : g->items.size() - 1;
        return Step::Redraw;
    }
    if (down) {
        g->sel = (g->sel + 1) % g->items.size();
        return Step::Redraw;
    }
    const Item it = g->items[g->sel];
    const int dir = (k & (HidNpadButton_Right | HidNpadButton_StickLRight)) ? 1
                    : (k & (HidNpadButton_Left | HidNpadButton_StickLLeft)) ? -1 : 0;
    if (dir) {
        if (it == Item::Type) {
            constexpr int n = sizeof(memsearch::kTypes) / sizeof(memsearch::kTypes[0]);
            int i = 0;
            while (i < n - 1 && memsearch::kTypes[i] != g->type) ++i;
            g->type = memsearch::kTypes[(i + n + dir) % n];
            buildMenu();
        } else if (it == Item::Tolerance) {
            constexpr int n = sizeof(memsearch::kEpsChoices) / sizeof(memsearch::kEpsChoices[0]);
            int i = 0;
            while (i < n - 1 && memsearch::kEpsChoices[i] < g->eps) ++i;
            g->eps = memsearch::kEpsChoices[(i + n + dir) % n];
        } else if (it == Item::Scope) {
            g->scope = (g->scope - 1 + 3 + dir) % 3 + 1;
        } else if (it == Item::Depth) {
            g->po.depth = (g->po.depth - 1 + 4 + dir) % 4 + 1;
        } else if (it == Item::MaxOffset) {
            static const u64 o[5] = {0x400, 0x1000, 0x4000, 0x10000, 0x40000};
            int i = 0;
            while (i < 4 && o[i] != g->po.max_offset) ++i;
            g->po.max_offset = o[(i + 5 + dir) % 5];
        } else {
            return Step::Stay;
        }
        return Step::Redraw;
    }
    if (!(k & HidNpadButton_A)) return Step::Stay;
    g->msg.clear();
    const double last = g->cands.empty() ? 0 : memsearch::asNumber(g->cands[0].value, g->st.type);
    switch (it) {
        case Item::Type:
        case Item::Tolerance:
        case Item::Scope:
        case Item::Depth:
        case Item::MaxOffset: break;
        case Item::Known: askNumber(Ask::KnownValue, "The value as the game shows it", 0, g->type); break;
        case Item::Unknown: newSearch(false, 0); break;
        case Item::Equal: askRefine(Op::Equal, "The value now", last); break;
        case Item::NotEqual: askRefine(Op::NotEqual, "Not equal to", last); break;
        case Item::Less: askRefine(Op::Less, "Now below", last); break;
        case Item::Greater: askRefine(Op::Greater, "Now above", last); break;
        case Item::IncreasedBy: askRefine(Op::IncreasedBy, "Increased by", 1, true); break;
        case Item::DecreasedBy: askRefine(Op::DecreasedBy, "Decreased by", 1, true); break;
        case Item::BitFlip:
            askRefine(Op::BitFlip, "Bits that changed (0: was 0 and now isn't)", 0, true);
            break;
        case Item::Increased: doRefine(Op::Increased, 0); break;
        case Item::Decreased: doRefine(Op::Decreased, 0); break;
        case Item::Changed: doRefine(Op::Changed, 0); break;
        case Item::Unchanged: doRefine(Op::Unchanged, 0); break;
        case Item::Cands:
            loadCands();
            g->mode = Mode::Cands;
            break;
        case Item::Chains:
            g->chain_sel = 0;
            g->mode = Mode::Chains;
            break;
        case Item::Reset:
            for (const auto& p : {candsPath(), snapPath(), newPath(), statePath()}) std::remove(p.c_str());
            g->have_state = false;
            g->stale = false;
            g->cands.clear();
            g->msg = "Search deleted (pointer paths kept).";
            break;
    }
    buildMenu();
    return Step::Redraw;
}

Step numberInput(u64 k, bool up, bool down) {
    if ((k & HidNpadButton_R) && g->allow_neg) {
        g->neg = !g->neg;
        return Step::Redraw;
    }
    u64 p = 1;
    for (int i = g->digits - 1; i > g->cursor; --i) p *= 10;
    const int digit = static_cast<int>((g->number / p) % 10);
    if (k & HidNpadButton_B) {
        g->mode = g->back;
        g->ask = Ask::None;
        return Step::Redraw;
    }
    if (k & HidNpadButton_A) {
        numberDone();
        return Step::Redraw;
    }
    if (k & HidNpadButton_Y) {
        std::string text, why;
        if (ui::keyboard(g->ask_title, memsearch::numberText(numberValue(), g->ask_type), text, why)) {
            double v = 0;
            if (parseTyped(text, v)) setNumber(v);
            else g->msg = "Not a number: " + text;
        } else {
            g->msg = "Keyboard: " + why + ". Use the D-pad.";
        }
        return Step::Redraw;
    }
    if (k & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
        g->cursor = g->cursor ? g->cursor - 1 : 0;
        return Step::Redraw;
    }
    if (k & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
        g->cursor = std::min(g->digits - 1, g->cursor + 1);
        return Step::Redraw;
    }
    if (k & HidNpadButton_X) {
        g->number = 0;
        return Step::Redraw;
    }
    if (up || down) {
        const int nd = (digit + (up ? 1 : 9)) % 10;
        u64 v = g->number - static_cast<u64>(digit) * p + static_cast<u64>(nd) * p;
        g->number = std::min(v, g->number_max);
        return Step::Redraw;
    }
    return Step::Stay;
}

Step candsInput(u64 k, bool up, bool down) {
    if (k & HidNpadButton_B) {
        g->mode = Mode::Menu;
        return Step::Redraw;
    }
    if (g->cands.empty()) return Step::Stay;
    if (up) {
        g->cand_sel = g->cand_sel ? g->cand_sel - 1 : g->cands.size() - 1;
        return Step::Redraw;
    }
    if (down) {
        g->cand_sel = (g->cand_sel + 1) % g->cands.size();
        return Step::Redraw;
    }
    const memsearch::Cand& c = g->cands[g->cand_sel];
    if (k & HidNpadButton_A) {
        const memsearch::Kind kind = g->bases.kindOf(c.addr);
        if (kind != memsearch::Kind::Main && kind != memsearch::Kind::Heap) {
            g->msg = "TrophyNX can't name this address: find a pointer path (X).";
            return Step::Redraw;
        }
        startRule(g->bases.text(c.addr), false, g->st.type);
        return Step::Redraw;
    }
    if (k & HidNpadButton_X) {
        pointerSearch(c);
        return Step::Redraw;
    }
    return Step::Stay;
}

Step chainsInput(u64 k, bool up, bool down) {
    if (k & HidNpadButton_B) {
        g->mode = Mode::Menu;
        return Step::Redraw;
    }
    if (g->chains.empty()) return Step::Stay;
    if (up) {
        g->chain_sel = g->chain_sel ? g->chain_sel - 1 : g->chains.size() - 1;
        return Step::Redraw;
    }
    if (down) {
        g->chain_sel = (g->chain_sel + 1) % g->chains.size();
        return Step::Redraw;
    }
    if (k & HidNpadButton_A) {
        startRule(g->chains[g->chain_sel], true, g->chains_type);
        return Step::Redraw;
    }
    if (k & HidNpadButton_Y) {
        askNumber(Ask::ChainsValue, "The value the game shows now", 0, g->chains_type);
        return Step::Redraw;
    }
    return Step::Stay;
}

Step achsInput(u64 k, bool up, bool down) {
    if (k & HidNpadButton_B) {
        g->mode = g->back == Mode::Achs ? Mode::Menu : g->back;
        return Step::Redraw;
    }
    if (up) {
        g->ach_sel = g->ach_sel ? g->ach_sel - 1 : g->achs.size() - 1;
        return Step::Redraw;
    }
    if (down) {
        g->ach_sel = (g->ach_sel + 1) % g->achs.size();
        return Step::Redraw;
    }
    if (k & HidNpadButton_A) {
        beginRule();
        return Step::Redraw;
    }
    return Step::Stay;
}

Step ruleInput(u64 k, bool up, bool down) {
    constexpr size_t n = sizeof(kRuleItems) / sizeof(kRuleItems[0]);
    memsearch::RuleSpec& r = g->rule;
    if (k & HidNpadButton_B) {
        g->mode = Mode::Achs;
        return Step::Redraw;
    }
    if (up || down) {
        g->rule_sel = (g->rule_sel + (up ? n - 1 : 1)) % n;
        return Step::Redraw;
    }
    const RuleItem it = kRuleItems[g->rule_sel];
    const int dir = (k & (HidNpadButton_Right | HidNpadButton_StickLRight)) ? 1
                    : (k & (HidNpadButton_Left | HidNpadButton_StickLLeft)) ? -1 : 0;
    if (dir) {
        if (it == RuleItem::Compare) {
            constexpr int m = sizeof(memsearch::kCmps) / sizeof(memsearch::kCmps[0]);
            int i = 0;
            while (i < m - 1 && r.cmp != memsearch::kCmps[i]) ++i;
            do i = (i + m + dir) % m; while (!cmpAllowed(memsearch::kCmps[i]));
            r.cmp = memsearch::kCmps[i];
            if (r.cmp == "&" && !isPowerOf2(r.target)) r.target = 1;   // a flag: bit 0 to start from
        } else if (it == RuleItem::Change) {
            constexpr int m = sizeof(memsearch::kChanges) / sizeof(memsearch::kChanges[0]);
            int i = 0;
            while (i < m - 1 && r.change != memsearch::kChanges[i]) ++i;
            do i = (i + m + dir) % m; while (r.cmp == "&" && std::string(memsearch::kChanges[i]) == "increase");
            r.change = memsearch::kChanges[i];
        } else if (it == RuleItem::Max) {
            g->rule_max_auto = !g->rule_max_auto;
            if (!g->rule_max_auto) r.max = 0;
        } else {
            return Step::Stay;
        }
        refreshMax();
        return Step::Redraw;
    }
    if (!(k & HidNpadButton_A)) return Step::Stay;
    const memsearch::Achievement& a = g->achs[g->ach_sel];
    switch (it) {
        case RuleItem::Compare:
        case RuleItem::Change: return Step::Stay;
        case RuleItem::Target:
            if (r.cmp == "&") askNumber(Ask::Target, "Bit mask (" + a.name + ")", r.target, Type::U32, true);
            else askNumber(Ask::Target, (r.change == "increase" ? "How much it rises (" : "Target (") + a.name + ")", r.target, r.type);
            break;
        case RuleItem::Max: askNumber(Ask::Max, "Ignore values above (0: no limit)", r.max, r.type, true); break;
        case RuleItem::Write: writeRule(); break;
    }
    return Step::Redraw;
}

std::string valueAt(u64 addr, Type t) {
    u64 raw = 0;
    return memsearch::readValue(reader(), addr, t, raw) ? memsearch::numberText(memsearch::asNumber(raw, t), t) : "?";
}

} // namespace

bool open(const std::vector<GameTarget>& targets, std::string& why) {
    dmnt::CheatProcessMetadata meta = {};
    switch (dmnt::open(meta)) {
        case dmnt::Open::Ok: break;
        case dmnt::Open::NoService: why = "Memory search: Atmosphere's cheat service (dmnt:cht) isn't available"; return false;
        case dmnt::Open::NoGame:
            why = "Memory search: no game is running. Start it, press HOME, open TrophyScout from the album, press L";
            return false;
        case dmnt::Open::NoMetadata: why = "Memory search: couldn't read the running game's details (dmnt:cht)"; return false;
    }
    delete g;
    g = new Screen();
    g->meta = meta;
    g->bases.main = meta.main_nso.base;
    g->bases.main_size = meta.main_nso.size;
    g->bases.heap = meta.heap.base;
    g->bases.heap_size = meta.heap.size;
    g->bases.alias = meta.alias.base;
    g->bases.alias_size = meta.alias.size;
    for (const auto& r : dmnt::dataRegions(meta)) {
        g->regions.push_back(memsearch::Region{r.base, r.size,
                                               r.kind == 0 ? memsearch::Kind::Main : r.kind == 1 ? memsearch::Kind::Heap
                                               : r.kind == 2 ? memsearch::Kind::Alias : memsearch::Kind::Other});
    }
    g->tid = selector::titleIdHex(meta.title_id);
    for (int i = 0; i < 8; ++i) g->build += fmt("%02X", meta.main_nso_build_id[i]);
    g->game = g->tid;
    for (const auto& t : targets) {
        if (t.title_id == meta.title_id) g->game = t.title_name.empty() ? t.display_name : t.title_name;
    }
    g->dir = "sdmc:/switch/TrophyScout/memsearch/" + g->tid;
    selector::ensureDirectoryRecursive(g->dir);
    g->have_state = memsearch::parseState(readText(statePath()), g->st);
    if (g->have_state) {
        g->type = g->st.type;
        if (memsearch::isFloat(g->st.type)) g->eps = g->st.eps;
        g->scope = g->st.scope;
        g->stale = g->st.pid != meta.process_id || g->st.build != g->build;
        if (g->stale) {
            g->msg = g->st.build != g->build ? "The game was updated since this search: start a new one."
                                             : "The game was restarted since this search: its addresses moved, start a new "
                                               "one (saved pointer paths still work: check them).";
        } else {
            g->msg = "Search loaded: refine it, or look at the candidates.";
        }
    } else {
        g->msg = "Pick the type (u32 for most counters, f32 for decimals), then a new search. Values are read while the "
                 "game is paused.";
    }
    loadCands();
    loadChains();
    buildMenu();
    applog::write("memsearch: %s build %s, %zu data regions", g->tid.c_str(), g->build.c_str(), g->regions.size());
    return true;
}

void close() {
    delete g;
    g = nullptr;
    dmnt::close();
}

Step update(u64 kDown, bool press_up, bool press_down) {
    if (!g) return Step::Leave;
    switch (g->mode) {
        case Mode::Menu: return menuInput(kDown, press_up, press_down);
        case Mode::Number: return numberInput(kDown, press_up, press_down);
        case Mode::Cands: return candsInput(kDown, press_up, press_down);
        case Mode::Chains: return chainsInput(kDown, press_up, press_down);
        case Mode::Achs: return achsInput(kDown, press_up, press_down);
        case Mode::Rule: return ruleInput(kDown, press_up, press_down);
        case Mode::Message:
            if (kDown & (HidNpadButton_A | HidNpadButton_B)) {
                g->mode = g->back == Mode::Message ? Mode::Menu : g->back;
                buildMenu();
                return Step::Redraw;
            }
            return Step::Stay;
    }
    return Step::Stay;
}

void render(size_t keyword_count, bool applet_mode) {
    if (!g) return;
    g->keywords = keyword_count;
    g->applet = applet_mode;
    std::vector<std::string> top = {"Game  : " + g->game + " [" + g->tid + "]  build " + g->build};
    std::vector<std::string> items;
    size_t sel = static_cast<size_t>(-1);
    std::string keys;
    std::string subtitle = "Memory search";
    if (g->have_state) {
        const std::string tn = std::string(memsearch::typeName(g->st.type)) +
                               (memsearch::isFloat(g->st.type) ? " +/- " + memsearch::numberText(g->st.eps, Type::F64) : "");
        top.push_back(fmt("Search: step %u, %s, %s: %llu %s%s", g->st.step, tn.c_str(),
                          scopeName(g->st.scope), static_cast<unsigned long long>(g->st.count),
                          g->st.snapshot ? "positions (snapshot)" : "candidate(s)", g->stale ? "  [OLD]" : ""));
        const size_t h = g->st.history.size();
        for (size_t i = h > 4 ? h - 4 : 0; i < h; ++i) top.push_back(fmt("  %zu. ", i + 1) + g->st.history[i]);
    } else {
        top.push_back("Search: none yet");
    }
    switch (g->mode) {
        case Mode::Menu:
            for (Item i : g->items) items.push_back(itemText(i));
            sel = g->sel;
            keys = "\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[Left/Right]\x1b[0m Change  \x1b[32m[A]\x1b[0m Do it  "
                   "\x1b[32m[B]\x1b[0m Back to the list\nSearch, go back to the game, open TrophyScout again, refine.";
            break;
        case Mode::Number: {
            subtitle = "Memory search: a number";
            top.push_back("");
            const std::string mx = memsearch::numberText(static_cast<double>(g->number_max) / pickerScale(), g->ask_type);
            top.push_back(g->ask_title + "  (" + (g->allow_neg ? "-" + mx : std::string("0")) + " to " + mx +
                          (g->frac ? ", 3 decimals" : "") + ", " + memsearch::typeName(g->ask_type) + ")");
            top.push_back("    " + pickerText() + "   = " + memsearch::numberText(numberValue(), g->ask_type));
            const size_t caret = 4 + (g->allow_neg ? 1 : 0) + static_cast<size_t>(g->cursor) +
                                 (g->frac && g->cursor >= g->digits - g->frac ? 1 : 0);
            top.push_back(std::string(caret, ' ') + "^");
            keys = "\x1b[32m[Left/Right]\x1b[0m Digit  \x1b[32m[Up/Down]\x1b[0m Change it  \x1b[32m[X]\x1b[0m 0  " +
                   std::string(g->allow_neg ? "\x1b[32m[R]\x1b[0m +/-  " : "") +
                   "\x1b[32m[Y]\x1b[0m Keyboard  \x1b[32m[A]\x1b[0m OK  \x1b[32m[B]\x1b[0m Cancel";
            break;
        }
        case Mode::Cands:
            subtitle = "Memory search: candidates";
            top.push_back(fmt("Showing %zu of %llu.     address              before    now", g->cands.size(),
                              static_cast<unsigned long long>(g->st.count)));
            for (size_t i = 0; i < g->cands.size(); ++i) {
                const auto& c = g->cands[i];
                // Live values only for the lines on screen: each is one read of the game's memory.
                const bool near = i + 30 >= g->cand_sel && i <= g->cand_sel + 30;
                items.push_back(fmt("%-36s %12s %12s", g->bases.text(c.addr).c_str(),
                                    memsearch::numberText(memsearch::asNumber(c.value, g->st.type), g->st.type).c_str(),
                                    near ? valueAt(c.addr, g->st.type).c_str() : ""));
            }
            sel = g->cand_sel;
            keys = "\x1b[32m[A]\x1b[0m Make a TrophyNX rule  \x1b[32m[X]\x1b[0m Find pointer paths (heap)  "
                   "\x1b[32m[B]\x1b[0m Back\nmain+ addresses stay put; heap+ ones can move when the game restarts.";
            break;
        case Mode::Chains:
            subtitle = "Memory search: pointer paths";
            top.push_back(fmt("%zu path(s), %s.     path                              now", g->chains.size(),
                              memsearch::typeName(g->chains_type)));
            for (size_t i = 0; i < g->chains.size(); ++i) {
                std::string now = "";
                if (i + 30 >= g->chain_sel && i <= g->chain_sel + 30) {
                    memsearch::Chain c;
                    u64 a = 0;
                    now = memsearch::parseChain(g->chains[i], c) && memsearch::resolve(c, g->bases, reader(), a)
                              ? valueAt(a, g->chains_type) : "-";
                }
                items.push_back(fmt("%-48s %10s", g->chains[i].c_str(), now.c_str()));
            }
            sel = g->chain_sel;
            keys = "\x1b[32m[A]\x1b[0m Make a TrophyNX rule  \x1b[32m[Y]\x1b[0m Keep the paths that read...  "
                   "\x1b[32m[B]\x1b[0m Back\nAfter a game restart, Y with the value on screen leaves the paths that hold.";
            break;
        case Mode::Achs:
            subtitle = "Memory search: which achievement?";
            top.push_back("Rule: " + std::string(memsearch::typeName(g->rule_type)) + " at " + g->rule_address);
            if (!g->achs.empty()) {
                const auto& a = g->achs[g->ach_sel];
                top.push_back("  " + a.name + (a.id.empty() ? "" : "  (" + a.id + ")") + "  - " + a.from);
                top.push_back("  " + a.desc);
            }
            for (const auto& a : g->achs) items.push_back(a.name + (a.desc.empty() ? "" : ": " + a.desc));
            sel = g->ach_sel;
            keys = "\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[A]\x1b[0m This one (then the rule)  \x1b[32m[B]\x1b[0m Back\n"
                   "Written to switch/TrophyNX/games/" + g->tid + ".json (the list as it was: .json.bak).";
            break;
        case Mode::Rule: {
            subtitle = "Memory search: the rule";
            const auto& a = g->achs[g->ach_sel];
            top.push_back("For   : " + a.name + (a.id.empty() ? "" : "  (" + a.id + ")"));
            if (!a.desc.empty()) top.push_back("        " + a.desc);
            top.push_back("Rule  : " + memsearch::describe(g->rule));
            std::string why;
            if (!memsearch::checkRule(g->rule, why)) top.push_back("        Can't be written: " + why);
            for (RuleItem i : kRuleItems) items.push_back(ruleItemText(i));
            sel = g->rule_sel;
            keys = "\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[Left/Right]\x1b[0m Change  \x1b[32m[A]\x1b[0m Type a number / "
                   "Write  \x1b[32m[B]\x1b[0m Back\nTrophyNX checks the rule once a second; it must hold 3 checks in a row.";
            break;
        }
        case Mode::Message:
            items = g->message;
            keys = "\x1b[32m[A]\x1b[0m/\x1b[32m[B]\x1b[0m OK";
            break;
    }
    ui::renderPanel(subtitle, top, items, sel, g->mode == Mode::Message ? "" : g->msg, keys, keyword_count, applet_mode);
}

} // namespace memscreen
