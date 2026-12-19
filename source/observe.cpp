#include "observe.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace observe {

namespace {

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> f;
    size_t a = 0;
    while (a < line.size()) {
        while (a < line.size() && (line[a] == ' ' || line[a] == '\t' || line[a] == '\r')) ++a;
        size_t b = a;
        while (b < line.size() && line[b] != ' ' && line[b] != '\t' && line[b] != '\r') ++b;
        if (b > a) f.push_back(line.substr(a, b - a));
        a = b;
    }
    return f;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool validLabel(const std::string& l) {
    if (l == "unlabeled" || l == "idle" || l == "action") return true;
    if (l.rfind("action:", 0) != 0 || l.size() == 7 || l.size() > 120) return false;
    for (char c : l) {
        if (c <= ' ' || c == 0x7F) return false;
    }
    return true;
}

bool isAction(const std::string& l) { return l == "action" || l.rfind("action:", 0) == 0; }

} // namespace

const char* verdictName(Verdict v) {
    static const char* const k[] = {"background", "correlated_once", "correlated_no_control", "inconsistent", "reproducible_correlation"};
    return k[static_cast<int>(v)];
}

std::string formatLine(const Checkpoint& c) {
    char head[96];
    std::snprintf(head, sizeof(head), "tso1 %u %llX ", c.seq, static_cast<unsigned long long>(c.pid));
    std::string s = head;
    s += (c.build.empty() ? "0" : c.build.substr(0, 16)) + " " + (validLabel(c.label) ? c.label : "unlabeled") + " ";
    static const char* const kHex = "0123456789abcdef";
    const size_t n = std::min(c.counters.size(), kMaxFunctions);
    s.reserve(s.size() + 2 * n + 1);
    for (size_t i = 0; i < n; ++i) {
        s += kHex[c.counters[i] >> 4];
        s += kHex[c.counters[i] & 15];
    }
    if (n == 0) s += "-";
    return s;
}

std::vector<Checkpoint> parse(const std::string& text, size_t* bad) {
    std::vector<Checkpoint> out;
    size_t nbad = 0, pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        const std::vector<std::string> f = fields(line);
        if (f.empty() || f[0][0] == '#') continue;
        Checkpoint c;
        bool ok = f.size() == 6 && f[0] == "tso1" && validLabel(f[4]) && (f[5] == "-" || f[5].size() % 2 == 0) &&
                  f[5].size() / 2 <= kMaxFunctions;
        if (ok) {
            char* end = nullptr;
            c.seq = static_cast<u32>(std::strtoul(f[1].c_str(), &end, 10));
            ok = end && *end == 0;
            c.pid = std::strtoull(f[2].c_str(), &end, 16);
            ok = ok && end && *end == 0;
            c.build = f[3];
            c.label = f[4];
            for (size_t i = 0; ok && f[5] != "-" && i + 1 < f[5].size(); i += 2) {
                const int hi = hexDigit(f[5][i]), lo = hexDigit(f[5][i + 1]);
                if (hi < 0 || lo < 0) ok = false;
                else c.counters.push_back(static_cast<u8>(hi * 16 + lo));
            }
        }
        if (ok) out.push_back(c);
        else ++nbad;
    }
    if (bad) *bad = nbad;
    return out;
}

std::string append(const std::string& existing, Checkpoint c) {
    std::vector<Checkpoint> all = parse(existing);
    c.seq = all.empty() ? 1 : all.back().seq + 1;
    all.push_back(c);
    const size_t from = all.size() > kMaxCheckpoints ? all.size() - kMaxCheckpoints : 0;
    std::string s = "# TrophyScout observations (source/observe.h): tso1 seq pid build label counters\n";
    for (size_t i = from; i < all.size(); ++i) s += formatLine(all[i]) + "\n";
    return s;
}

Comparison compare(const std::vector<Checkpoint>& cps, const std::vector<std::string>& names, const std::string& build) {
    Comparison r;
    r.checkpoints = cps.size();
    struct Iv {
        std::string label;
        std::vector<int> d;
    };
    std::vector<Iv> ivs;
    for (size_t i = 1; i < cps.size(); ++i) {
        const Checkpoint &a = cps[i - 1], &b = cps[i];
        if (!build.empty() && (b.build.compare(0, 16, build.substr(0, 16)) != 0 || a.build != b.build)) {
            ++r.skipped;
            continue;
        }
        if (a.pid != b.pid || a.build != b.build || a.counters.size() != b.counters.size() || b.counters.empty()) {
            ++r.skipped;   // another run of the game, or another recording: no interval across it
            continue;
        }
        Iv iv;
        iv.label = b.label;
        iv.d.resize(b.counters.size());
        for (size_t k = 0; k < b.counters.size(); ++k) iv.d[k] = static_cast<u8>(b.counters[k] - a.counters[k]);
        ivs.push_back(iv);
        if (b.label == "idle") ++r.idle;
        else if (isAction(b.label)) {
            ++r.action;
            if (std::find(r.labels.begin(), r.labels.end(), b.label) == r.labels.end()) r.labels.push_back(b.label);
        } else ++r.unlabeled;
    }
    r.intervals = ivs.size();
    if (r.skipped) r.notes.push_back(std::to_string(r.skipped) + " pair(s) of checks not compared (game restarted, other build or other recording)");
    if (!r.action) {
        r.notes.push_back("no action interval: hold ZR while pressing - after doing one action, and ZL after doing nothing");
        return r;
    }
    if (!r.idle) r.notes.push_back("no idle interval: nothing tells background functions apart (hold ZL with - after doing nothing)");
    const size_t n = ivs.empty() ? 0 : ivs.back().d.size();
    for (const std::string& label : r.labels) {
        std::vector<FunctionStats> per;
        for (size_t k = 0; k < n; ++k) {
            FunctionStats s;
            s.index = k;
            s.name = k < names.size() ? names[k] : "function " + std::to_string(k);
            s.label = label;
            std::map<std::string, bool> other_seen;
            for (const Iv& iv : ivs) {
                if (k >= iv.d.size()) continue;
                const int d = iv.d[k];
                if (iv.label == label) {
                    ++s.total;
                    if (d) {
                        ++s.fired;
                        s.deltas.push_back(d);
                    }
                } else if (iv.label == "idle") {
                    ++s.idle_total;
                    s.idle_fired += d != 0;
                } else if (isAction(iv.label) && d) {
                    other_seen[iv.label] = true;
                }
            }
            if (!s.fired) continue;
            s.other_fired = other_seen.size();
            s.same_count = std::all_of(s.deltas.begin(), s.deltas.end(), [&](int d) { return d == s.deltas[0]; });
            const double others = r.labels.size() > 1 ? static_cast<double>(s.other_fired) / static_cast<double>(r.labels.size() - 1) : 0.0;
            s.score = static_cast<double>(s.fired) / static_cast<double>(s.total) -
                      (s.idle_total ? static_cast<double>(s.idle_fired) / static_cast<double>(s.idle_total) : 0.0) - 0.5 * others;
            if (s.idle_fired) {
                s.verdict = Verdict::Background;
                s.why = "ran in " + std::to_string(s.idle_fired) + " of " + std::to_string(s.idle_total) + " idle interval(s)";
            } else if (!s.idle_total) {
                s.verdict = Verdict::CorrelatedNoControl;
                s.why = "ran in " + std::to_string(s.fired) + " of " + std::to_string(s.total) + " action interval(s); no idle interval to compare";
            } else if (s.fired == 1) {
                s.verdict = Verdict::CorrelatedOnce;
                s.why = "ran in 1 of " + std::to_string(s.total) + " action interval(s), in no idle one: repeat the action to tell";
            } else if (s.fired >= 2 && s.fired * 3 >= s.total * 2) {
                s.verdict = Verdict::Reproducible;
                s.why = "ran in " + std::to_string(s.fired) + " of " + std::to_string(s.total) + " action intervals, in none of " +
                        std::to_string(s.idle_total) + " idle" + (s.same_count ? ", " + std::to_string(s.deltas[0]) + " run(s) each time" : "");
            } else {
                s.verdict = Verdict::Inconsistent;
                s.why = "ran in only " + std::to_string(s.fired) + " of " + std::to_string(s.total) + " action intervals";
            }
            if (s.other_fired) s.why += "; also ran after " + std::to_string(s.other_fired) + " other action(s)";
            per.push_back(s);
        }
        std::stable_sort(per.begin(), per.end(), [](const FunctionStats& a, const FunctionStats& b) {
            if (a.verdict != b.verdict) return static_cast<int>(a.verdict) > static_cast<int>(b.verdict);
            if (a.score != b.score) return a.score > b.score;
            if (a.same_count != b.same_count) return a.same_count;
            const int ra = *std::max_element(a.deltas.begin(), a.deltas.end()), rb = *std::max_element(b.deltas.begin(), b.deltas.end());
            if (ra != rb) return ra < rb;   // rarer runs are more specific
            return a.index < b.index;
        });
        r.ranked.insert(r.ranked.end(), per.begin(), per.end());
    }
    return r;
}

json::Value toJson(const Comparison& c, size_t max) {
    auto num = [](size_t v) { return json::Value::num(std::to_string(v)); };
    json::Value o = json::Value::object();
    o.set("checkpoints", num(c.checkpoints));
    o.set("intervals", num(c.intervals));
    o.set("idle_intervals", num(c.idle));
    o.set("action_intervals", num(c.action));
    o.set("unlabeled_intervals", num(c.unlabeled));
    json::Value labels = json::Value::array();
    for (const auto& l : c.labels) labels.items.push_back(json::Value::str(l));
    o.set("action_labels", labels);
    json::Value a = json::Value::array();
    std::map<std::string, size_t> per_label;
    for (const auto& s : c.ranked) {
        if (s.verdict == Verdict::Background || per_label[s.label]++ >= max) continue;
        json::Value x = json::Value::object();
        x.set("label", json::Value::str(s.label));
        x.set("hook_index", num(s.index));
        x.set("function", json::Value::str(s.name));
        x.set("verdict", json::Value::str(verdictName(s.verdict)));
        x.set("fired", num(s.fired));
        x.set("action_intervals", num(s.total));
        x.set("idle_fired", num(s.idle_fired));
        x.set("idle_intervals", num(s.idle_total));
        x.set("other_actions", num(s.other_fired));
        json::Value d = json::Value::array();
        for (int v : s.deltas) d.items.push_back(json::Value::num(std::to_string(v)));
        x.set("runs", d);
        x.set("same_count", json::Value::boolean(s.same_count));
        char sc[32];
        std::snprintf(sc, sizeof(sc), "%.3f", s.score);
        x.set("score", json::Value::num(sc));
        x.set("why", json::Value::str(s.why));
        a.items.push_back(x);
    }
    o.set("candidates", a);
    size_t bg = 0;
    for (const auto& s : c.ranked) bg += s.verdict == Verdict::Background;
    o.set("background_left_out", num(bg));
    json::Value notes = json::Value::array();
    for (const auto& n : c.notes) notes.items.push_back(json::Value::str(n));
    o.set("notes", notes);
    o.set("caution", json::Value::str("Correlation across checks, not cause. A function is an unlock function only once a hook on it "
                                      "unlocks the achievement in-game."));
    return o;
}

std::vector<std::string> toLines(const Comparison& c, size_t max) {
    std::vector<std::string> out;
    out.push_back(std::to_string(c.intervals) + " interval(s): " + std::to_string(c.action) + " action, " + std::to_string(c.idle) +
                  " idle, " + std::to_string(c.unlabeled) + " unlabeled");
    for (const auto& n : c.notes) out.push_back(n);
    std::map<std::string, size_t> per_label;
    for (const auto& s : c.ranked) {
        if (s.verdict == Verdict::Background || per_label[s.label]++ >= max) continue;
        out.push_back("  [" + s.label + "] " + verdictName(s.verdict) + ": " + s.name + " (" + s.why + ")");
    }
    return out;
}

} // namespace observe
