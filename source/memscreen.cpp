#include "memscreen.h"

#include "applog.h"
#include "dmnt.h"
#include "memsearch.h"
#include "ui.h"

#include <switch.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace memscreen {

namespace {

using memsearch::Op;

enum class Mode { Menu, Number, Cands, Chains, Achs, Message };

// What the menu's lines do.
enum class Item { Type, Scope, Known, Unknown, Equal, Increased, IncreasedBy, Decreased, DecreasedBy, Changed, Unchanged,
                  Cands, Depth, MaxOffset, Chains, Reset };

// What a number typed in the picker is for.
enum class Ask { None, KnownValue, EqualValue, IncreasedBy, DecreasedBy, ChainsValue, Target };

struct Screen {
    dmnt::CheatProcessMetadata meta = {};
    memsearch::Bases bases;
    std::vector<memsearch::Region> regions;   // every data region of the game, by kind
    std::string tid, build, game, dir;
    memsearch::State st;
    bool have_state = false;
    bool stale = false;                       // the saved search is from another game process / version

    int width = 4, scope = 3;
    memsearch::PointerOptions po;

    Mode mode = Mode::Menu, back = Mode::Menu;
    std::vector<Item> items;
    size_t sel = 0;
    std::string msg;

    // number picker
    Ask ask = Ask::None;
    std::string ask_title;
    u64 number = 0;
    int digits = 10, cursor = 9;
    u64 number_max = 0xFFFFFFFFull;

    std::vector<memsearch::Cand> cands;   // the first ones of the candidates file
    size_t cand_sel = 0;
    std::vector<std::string> chains;      // saved pointer paths (text)
    int chains_width = 4;
    size_t chain_sel = 0;

    std::vector<memsearch::Achievement> achs;
    size_t ach_sel = 0;
    std::string rule_address;             // the address the rule being made reads
    bool rule_pointer = false;
    int rule_width = 4;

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
    g->chains_width = 4;
    const std::string t = readText(chainsPath());
    size_t pos = 0;
    while (pos < t.size()) {
        size_t nl = t.find('\n', pos);
        if (nl == std::string::npos) nl = t.size();
        std::string l = t.substr(pos, nl - pos);
        pos = nl + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("# width=", 0) == 0) g->chains_width = std::atoi(l.c_str() + 8);
        else if (!l.empty() && l[0] != '#') g->chains.push_back(l);
    }
    if (!memsearch::validWidth(g->chains_width)) g->chains_width = 4;
}

bool saveChains() {
    std::string t = fmt("# TrophyScout pointer paths for %s, build %s\n# width=%d\n", g->tid.c_str(), g->build.c_str(),
                        g->chains_width);
    for (const auto& c : g->chains) t += c + "\n";
    return writeText(chainsPath(), t);
}

void saveState() {
    if (!writeText(statePath(), memsearch::writeState(g->st))) g->msg = "Couldn't save the search in " + statePath();
}

void loadCands() {
    g->cands.clear();
    g->cand_sel = 0;
    if (g->have_state && !g->st.snapshot && g->st.step > 0) g->cands = memsearch::readCands(candsPath(), 0, 500);
}

void buildMenu() {
    auto& it = g->items;
    it.clear();
    it.push_back(Item::Type);
    it.push_back(Item::Scope);
    it.push_back(Item::Known);
    it.push_back(Item::Unknown);
    if (g->have_state && g->st.step > 0 && !g->stale) {
        for (Item i : {Item::Equal, Item::Increased, Item::IncreasedBy, Item::Decreased, Item::DecreasedBy, Item::Changed,
                       Item::Unchanged}) {
            it.push_back(i);
        }
        if (!g->st.snapshot) it.push_back(Item::Cands);
    }
    it.push_back(Item::Depth);
    it.push_back(Item::MaxOffset);
    if (!g->chains.empty()) it.push_back(Item::Chains);
    if (g->have_state) it.push_back(Item::Reset);
    if (g->sel >= it.size()) g->sel = 0;
}

std::string itemText(Item i) {
    switch (i) {
        case Item::Type: return std::string("Type for a new search : < ") + memsearch::widthName(g->width) + " >";
        case Item::Scope: return std::string("Where to search       : < ") + scopeName(g->scope) + " >";
        case Item::Known: return "New search: a value I can see (gallery items, money...)";
        case Item::Unknown: return "New search: unknown value (snapshot of the memory)";
        case Item::Equal: return "Refine: now equal to...";
        case Item::Increased: return "Refine: increased";
        case Item::IncreasedBy: return "Refine: increased by...";
        case Item::Decreased: return "Refine: decreased";
        case Item::DecreasedBy: return "Refine: decreased by...";
        case Item::Changed: return "Refine: changed";
        case Item::Unchanged: return "Refine: unchanged (do nothing in the game first)";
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

void askNumber(Ask a, const std::string& title, u64 initial, int width) {
    g->ask = a;
    g->ask_title = title;
    g->number_max = memsearch::maxValue(width);
    g->digits = width == 1 ? 3 : width == 2 ? 5 : 10;
    g->cursor = g->digits - 1;
    g->number = std::min<u64>(initial, g->number_max);
    g->back = g->mode;
    g->mode = Mode::Number;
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

void newSearch(bool known, u32 value) {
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
    s.width = g->width;
    s.scope = g->scope;
    s.bases = g->bases;
    s.regions = rs;
    std::remove(candsPath().c_str());
    std::remove(snapPath().c_str());
    std::string why;
    u64 n = 0;
    bool ok;
    const std::string detail = fmt("%s, %s: %llu MB", memsearch::widthName(g->width), scopeName(g->scope),
                                   static_cast<unsigned long long>(bytes >> 20));
    if (known) {
        ok = memsearch::searchKnown(rs, reader(), g->width, value, candsPath(), n, why,
                                    progressFor(fmt("Searching for %u", value), detail));
        s.history.push_back(fmt("%s equal to %u: %llu", memsearch::widthName(g->width), value, static_cast<unsigned long long>(n)));
    } else {
        ok = memsearch::snapshot(rs, reader(), g->width, snapPath(), n, why, progressFor("Copying the memory to the SD card", detail));
        s.snapshot = true;
        s.history.push_back(fmt("%s unknown value: snapshot of %llu MB", memsearch::widthName(g->width),
                                static_cast<unsigned long long>(bytes >> 20)));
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

void doRefine(Op op, u32 arg) {
    const std::string in = g->st.snapshot ? snapPath() : candsPath();
    u64 n = 0;
    std::string why;
    const std::string what = memsearch::opName(op) +
                             (op == Op::Equal || op == Op::IncreasedBy || op == Op::DecreasedBy ? fmt(" %u", arg) : std::string());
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
    g->msg = n == 0 ? std::string("No candidate left: the value may be stored differently (another type, or a float). Start again.")
             : n <= 20 ? fmt("%llu left: see Candidates.", static_cast<unsigned long long>(n))
                       : fmt("%llu left. Back to the game, change it again, refine again.", static_cast<unsigned long long>(n));
}

void startRule(const std::string& address, bool pointer, int width) {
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
    g->rule_width = width;
    g->ach_sel = 0;
    g->back = g->mode;
    g->mode = Mode::Achs;
}

void writeRule(u32 target) {
    const memsearch::Achievement& a = g->achs[g->ach_sel];
    memsearch::RuleSpec r;
    r.address = g->rule_address;
    r.width = g->rule_width;
    r.cmp = ">=";
    r.target = target;
    // A pointer read during a loading screen can give anything: a ceiling keeps it from unlocking.
    if (g->rule_pointer && r.width == 4) r.max = 9999999;
    r.build = g->build;
    std::string what, why;
    const bool ok = memsearch::writeRule("sdmc:", g->tid, g->game, a, r, what, why);
    applog::write("memsearch rule %s %s %s >= %u: %s", g->tid.c_str(), a.name.c_str(), r.address.c_str(), target,
                  ok ? what.c_str() : why.c_str());
    if (!ok) {
        showMessage({"Couldn't write the rule: " + why}, Mode::Achs);
        return;
    }
    std::vector<std::string> L = {what, "",
                                  "Rule: " + std::string(memsearch::widthName(r.width)) + " at " + r.address + fmt(" >= %u", target),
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
    const u32 v = static_cast<u32>(g->number);
    g->mode = g->back;
    switch (g->ask) {
        case Ask::KnownValue: newSearch(true, v); break;
        case Ask::EqualValue: doRefine(Op::Equal, v); break;
        case Ask::IncreasedBy: doRefine(Op::IncreasedBy, v); break;
        case Ask::DecreasedBy: doRefine(Op::DecreasedBy, v); break;
        case Ask::ChainsValue: {
            std::vector<std::string> keep;
            for (const auto& t : g->chains) {
                memsearch::Chain c;
                u64 a = 0;
                u32 cur = 0;
                if (memsearch::parseChain(t, c) && memsearch::resolve(c, g->bases, reader(), a) &&
                    memsearch::readValue(reader(), a, g->chains_width, cur) && cur == v) {
                    keep.push_back(t);
                }
            }
            g->msg = fmt("%zu of %zu path(s) read %u now.", keep.size(), g->chains.size(), v) +
                     (keep.empty() ? " None left: none of them survived; search again." : "");
            g->chains = keep;
            g->chain_sel = 0;
            saveChains();
            if (g->chains.empty()) g->mode = Mode::Menu;
            break;
        }
        case Ask::Target: writeRule(v); break;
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
    g->chains_width = g->st.width;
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
            static const int w[3] = {1, 2, 4};
            int i = g->width == 1 ? 0 : g->width == 2 ? 1 : 2;
            g->width = w[(i + 3 + dir) % 3];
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
    const u32 last = g->cands.empty() ? 0 : g->cands[0].value;
    switch (it) {
        case Item::Type:
        case Item::Scope:
        case Item::Depth:
        case Item::MaxOffset: break;
        case Item::Known: askNumber(Ask::KnownValue, "The value as the game shows it", 0, g->width); break;
        case Item::Unknown: newSearch(false, 0); break;
        case Item::Equal: askNumber(Ask::EqualValue, "The value now", last, g->st.width); break;
        case Item::IncreasedBy: askNumber(Ask::IncreasedBy, "Increased by", 1, g->st.width); break;
        case Item::DecreasedBy: askNumber(Ask::DecreasedBy, "Decreased by", 1, g->st.width); break;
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
        if (ui::keyboard(g->ask_title, std::to_string(g->number), text, why)) {
            u64 v = 0;
            for (char c : text) {
                if (c >= '0' && c <= '9') v = std::min<u64>(v * 10 + static_cast<u64>(c - '0'), g->number_max);
            }
            g->number = v;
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
        startRule(g->bases.text(c.addr), false, g->st.width);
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
        startRule(g->chains[g->chain_sel], true, g->chains_width);
        return Step::Redraw;
    }
    if (k & HidNpadButton_Y) {
        askNumber(Ask::ChainsValue, "The value the game shows now", 0, g->chains_width);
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
        const memsearch::Achievement& a = g->achs[g->ach_sel];
        askNumber(Ask::Target, "Unlocks when the value is at least (" + a.name + ")",
                  memsearch::targetFromText(a.desc + " " + a.name), g->rule_width);
        g->back = Mode::Achs;
        return Step::Redraw;
    }
    return Step::Stay;
}

std::string valueAt(u64 addr, int width) {
    u32 v = 0;
    return memsearch::readValue(reader(), addr, width, v) ? std::to_string(v) : "?";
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
        g->width = g->st.width;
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
        g->msg = "Pick the type (u32 for most counters), then a new search. Values are read while the game is paused.";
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
        top.push_back(fmt("Search: step %u, %s, %s: %llu %s%s", g->st.step, memsearch::widthName(g->st.width),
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
            top.push_back(g->ask_title + fmt("  (0 to %llu)", static_cast<unsigned long long>(g->number_max)));
            char b[16];
            std::snprintf(b, sizeof(b), "%0*llu", g->digits, static_cast<unsigned long long>(g->number));
            top.push_back(std::string("    ") + b + fmt("   = %llu", static_cast<unsigned long long>(g->number)));
            top.push_back(std::string(4 + static_cast<size_t>(g->cursor), ' ') + "^");
            keys = "\x1b[32m[Left/Right]\x1b[0m Digit  \x1b[32m[Up/Down]\x1b[0m Change it  \x1b[32m[X]\x1b[0m 0  "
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
                items.push_back(fmt("%-36s %10u %10s", g->bases.text(c.addr).c_str(), c.value,
                                    near ? valueAt(c.addr, g->st.width).c_str() : ""));
            }
            sel = g->cand_sel;
            keys = "\x1b[32m[A]\x1b[0m Make a TrophyNX rule  \x1b[32m[X]\x1b[0m Find pointer paths (heap)  "
                   "\x1b[32m[B]\x1b[0m Back\nmain+ addresses stay put; heap+ ones can move when the game restarts.";
            break;
        case Mode::Chains:
            subtitle = "Memory search: pointer paths";
            top.push_back(fmt("%zu path(s), %s.     path                              now", g->chains.size(),
                              memsearch::widthName(g->chains_width)));
            for (size_t i = 0; i < g->chains.size(); ++i) {
                std::string now = "";
                if (i + 30 >= g->chain_sel && i <= g->chain_sel + 30) {
                    memsearch::Chain c;
                    u64 a = 0;
                    now = memsearch::parseChain(g->chains[i], c) && memsearch::resolve(c, g->bases, reader(), a)
                              ? valueAt(a, g->chains_width) : "-";
                }
                items.push_back(fmt("%-48s %10s", g->chains[i].c_str(), now.c_str()));
            }
            sel = g->chain_sel;
            keys = "\x1b[32m[A]\x1b[0m Make a TrophyNX rule  \x1b[32m[Y]\x1b[0m Keep the paths that read...  "
                   "\x1b[32m[B]\x1b[0m Back\nAfter a game restart, Y with the value on screen leaves the paths that hold.";
            break;
        case Mode::Achs:
            subtitle = "Memory search: which achievement?";
            top.push_back("Rule: " + std::string(memsearch::widthName(g->rule_width)) + " at " + g->rule_address);
            if (!g->achs.empty()) {
                const auto& a = g->achs[g->ach_sel];
                top.push_back("  " + a.name + (a.id.empty() ? "" : "  (" + a.id + ")") + "  - " + a.from);
                top.push_back("  " + a.desc);
            }
            for (const auto& a : g->achs) items.push_back(a.name + (a.desc.empty() ? "" : ": " + a.desc));
            sel = g->ach_sel;
            keys = "\x1b[32m[Up/Down]\x1b[0m Move  \x1b[32m[A]\x1b[0m This one  \x1b[32m[B]\x1b[0m Back\n"
                   "Written to switch/TrophyNX/games/" + g->tid + ".json (the list as it was: .json.bak).";
            break;
        case Mode::Message:
            items = g->message;
            keys = "\x1b[32m[A]\x1b[0m/\x1b[32m[B]\x1b[0m OK";
            break;
    }
    ui::renderPanel(subtitle, top, items, sel, g->mode == Mode::Message ? "" : g->msg, keys, keyword_count, applet_mode);
}

} // namespace memscreen
