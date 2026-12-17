#include "reflist.h"

#include "analyzer.h"

#include <algorithm>
#include <cstdio>
#include <tuple>

namespace reflist {

namespace {

bool isLower(char c) { return c >= 'a' && c <= 'z'; }
bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isAlnum(char c) { return isLower(c) || isUpper(c) || isDigit(c); }

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (isUpper(c)) c = static_cast<char>(c + 32);
    }
    return s;
}

bool noise(const std::string& w) {
    static const char* kNoise[] = {"ach", "achv", "achiev", "achievement", "achievements", "trophy", "trophies",
                                   "troph", "steam", "psn", "id"};
    for (const char* n : kNoise) {
        if (w == n) return true;
    }
    return false;
}

std::string joined(const std::vector<std::string>& w) {
    std::string s;
    for (const auto& x : w) s += x;
    return s;
}

bool number(const std::string& w) { return !w.empty() && isDigit(w[0]); }

// short is a subsequence of long that starts with the same letter: clk ~ cloak, abl ~ ability, tra ~ transversium.
bool abbreviation(const std::string& s, const std::string& l) {
    if (s.size() < 3 || s.size() >= l.size() || s[0] != l[0]) return false;
    size_t j = 0;
    for (char c : l) {
        if (j < s.size() && c == s[j]) ++j;
    }
    return j == s.size();
}

double wordScore(const std::string& a, const std::string& b) {
    if (a == b) return 1.0;
    const std::string& s = a.size() < b.size() ? a : b;
    const std::string& l = a.size() < b.size() ? b : a;
    if (s.size() >= 3 && l.compare(0, s.size(), s) == 0) return 0.85;   // complete ~ completed, bul ~ bullet
    if (abbreviation(s, l)) return 0.75;
    return 0.0;
}

// Dice coefficient of the letter words (numbers must be the same), 0 when unrelated.
double wordsScore(const std::vector<std::string>& fw, const std::vector<std::string>& rw) {
    std::vector<std::string> fn, rn, fl, rl;
    for (const auto& w : fw) (number(w) ? fn : fl).push_back(w);
    for (const auto& w : rw) (number(w) ? rn : rl).push_back(w);
    auto canon = [](std::vector<std::string>& v) {
        for (auto& n : v) {
            n.erase(0, std::min(n.find_first_not_of('0'), n.size() - 1));   // 01 == 1
        }
        std::sort(v.begin(), v.end());
    };
    canon(fn);
    canon(rn);
    if (fn != rn || fl.empty() || rl.empty()) return 0.0;
    std::vector<bool> used(rl.size(), false);
    double sum = 0;
    for (const auto& f : fl) {
        double best = 0;
        size_t at = 0;
        for (size_t j = 0; j < rl.size(); ++j) {
            if (used[j]) continue;
            const double s = wordScore(f, rl[j]);
            if (s > best) best = s, at = j;
        }
        if (best > 0) used[at] = true, sum += best;
    }
    return 2.0 * sum / static_cast<double>(fl.size() + rl.size());
}

} // namespace

std::vector<std::string> words(const std::string& in) {
    std::string s = in;
    const size_t scope = s.rfind("::");
    if (scope != std::string::npos) s = s.substr(scope + 2);   // EAchievement::BOSS_RUSH -> BOSS_RUSH
    std::vector<std::string> out;
    std::string w;
    auto flush = [&]() {
        if (!w.empty()) {
            const std::string l = lower(w);
            if (!noise(l)) out.push_back(l);
            w.clear();
        }
    };
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (!isAlnum(c)) {
            flush();
            continue;
        }
        if (!w.empty()) {
            const char p = w.back();
            const bool boundary = (isDigit(c) != isDigit(p)) || (isUpper(c) && isLower(p)) ||
                                  (isUpper(c) && isUpper(p) && i + 1 < s.size() && isLower(s[i + 1]));   // HTMLParser
            if (boundary) flush();
        }
        w.push_back(c);
    }
    flush();
    return out;
}

int similarity(const std::string& found, const Entry& ref, std::string& how) {
    const std::vector<std::string> fw = words(found);
    if (fw.empty()) return 0;
    const std::string f = joined(fw);
    const std::vector<std::string> iw = words(ref.id), nw = words(ref.name);
    if (!iw.empty() && joined(iw) == f) {
        how = "id";
        return 100;
    }
    if (!nw.empty() && joined(nw) == f) {
        how = "name";
        return 90;
    }
    const double best = std::max(wordsScore(fw, iw), wordsScore(fw, nw));
    if (best < 0.6) return 0;
    how = "guess";
    return 40 + static_cast<int>(best * 40);
}

std::vector<Match> match(const List& list, const std::vector<std::string>& found) {
    std::vector<std::tuple<int, size_t, size_t, std::string>> pairs;   // score, found, ref, how
    for (size_t i = 0; i < found.size(); ++i) {
        for (size_t j = 0; j < list.entries.size(); ++j) {
            std::string how;
            const int s = similarity(found[i], list.entries[j], how);
            if (s > 0) pairs.emplace_back(s, i, j, how);
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return std::get<0>(a) > std::get<0>(b); });
    std::vector<Match> out(found.size());
    std::vector<bool> taken(list.entries.size(), false);
    for (const auto& p : pairs) {
        const size_t i = std::get<1>(p), j = std::get<2>(p);
        if (out[i].ref >= 0 || taken[j]) continue;
        out[i].ref = static_cast<int>(j);
        out[i].score = std::get<0>(p);
        out[i].how = std::get<3>(p);
        taken[j] = true;
    }
    return out;
}

size_t apply(const List& list, Analysis& a) {
    std::vector<std::string> found;
    for (const auto& e : a.achievement_enums) {
        for (const auto& m : e.members) found.push_back(m.name);
    }
    for (const auto& s : a.achievement_ids) {
        if (std::find(found.begin(), found.end(), s.text) == found.end()) found.push_back(s.text);
    }
    const std::vector<Match> m = match(list, found);
    a.reference_source = list.source;
    a.reference.clear();
    for (const auto& e : list.entries) {
        RefAchievement r;
        r.id = e.id;
        r.name = e.name;
        r.desc = e.desc;
        r.hidden = e.hidden;
        a.reference.push_back(r);
    }
    size_t n = 0;
    for (size_t i = 0; i < m.size(); ++i) {
        if (m[i].ref < 0) continue;
        a.reference[static_cast<size_t>(m[i].ref)].found = found[i];
        a.reference[static_cast<size_t>(m[i].ref)].how = m[i].how;
        ++n;
    }
    // Few names matched, but the list's ids are numbered like the biggest enum's values (ACHIEVEMENT_00..).
    const AchievementEnum* big = nullptr;
    for (const auto& e : a.achievement_enums) {
        if (!big || e.members.size() > big->members.size()) big = &e;
    }
    if (big && n * 2 < big->members.size()) {
        std::vector<std::string> ids;
        for (const auto& e : list.entries) ids.push_back(e.id);
        std::vector<long long> values;
        for (const auto& mbr : big->members) values.push_back(mbr.value);
        const std::vector<int> num = byNumber(ids, values);
        size_t by_number = 0;
        for (size_t k = 0; k < num.size(); ++k) by_number += num[k] >= 0;
        if (by_number > n) {
            for (auto& r : a.reference) {
                r.found.clear();
                r.how.clear();
            }
            for (size_t k = 0; k < num.size(); ++k) {
                if (num[k] < 0) continue;
                a.reference[static_cast<size_t>(num[k])].found = big->members[k].name;
                a.reference[static_cast<size_t>(num[k])].how = "number";
            }
            n = by_number;
        }
    }
    return n;
}

std::vector<int> byNumber(const std::vector<std::string>& ref_ids, const std::vector<long long>& values) {
    std::vector<int> out(values.size(), -1);
    if (ref_ids.empty() || values.empty()) return out;
    std::string prefix;
    std::vector<long long> num(ref_ids.size(), -1);
    for (size_t i = 0; i < ref_ids.size(); ++i) {
        const std::string& id = ref_ids[i];
        size_t d = id.size();
        while (d > 0 && isDigit(id[d - 1])) --d;
        if (d == id.size() || id.size() - d > 6) return out;
        if (i == 0) prefix = id.substr(0, d);
        else if (id.compare(0, d, prefix) != 0 || d != prefix.size()) return out;
        num[i] = std::stoll(id.substr(d));
    }
    size_t best_hits = 0;
    int best_shift = 0;
    for (int shift = 0; shift <= 1; ++shift) {
        size_t hits = 0;
        for (long long v : values) hits += std::count(num.begin(), num.end(), v + shift) == 1;
        if (hits > best_hits) {
            best_hits = hits;
            best_shift = shift;
        }
    }
    // Most of both sides agree: same count give or take a few, nearly every value found.
    if (best_hits * 10 < values.size() * 9 || best_hits * 10 < ref_ids.size() * 8) return out;
    for (size_t k = 0; k < values.size(); ++k) {
        for (size_t i = 0; i < num.size(); ++i) {
            if (num[i] == values[k] + best_shift) out[k] = static_cast<int>(i);
        }
    }
    return out;
}

bool parse(const std::string& text_in, List& out, std::string& why) {
    std::string text = text_in;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) text.erase(0, 3);   // UTF-8 BOM
    std::vector<std::string> lines;
    bool pipes = false;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string line = trim(text.substr(pos, nl - pos));
        pos = nl + 1;
        if (line.empty()) continue;
        if (line[0] == '#') {
            const std::string c = trim(line.substr(1));
            if (c.compare(0, 7, "source:") == 0) {
                out.source = trim(c.substr(7));
            } else {
                const size_t colon = c.find(':');
                const std::string k = colon == std::string::npos ? "" : trim(c.substr(0, colon));
                if (!k.empty() && k.size() <= 24 && k.find_first_of(" \t|") == std::string::npos) {
                    out.meta.emplace_back(lower(k), trim(c.substr(colon + 1)));
                }
            }
            continue;
        }
        if (line.find('|') != std::string::npos) pipes = true;
        lines.push_back(line);
    }
    if (pipes) {
        for (const auto& line : lines) {
            std::vector<std::string> f;
            size_t a = 0;
            while (true) {
                const size_t b = line.find('|', a);
                f.push_back(trim(line.substr(a, b == std::string::npos ? std::string::npos : b - a)));
                if (b == std::string::npos) break;
                a = b + 1;
            }
            Entry e;
            if (f.size() == 1) {
                e.name = f[0];
            } else if (f.size() == 2) {
                e.name = f[0];
                e.desc = f[1];
            } else {
                e.id = f[0];
                e.name = f[1];
                e.desc = f[2];
                e.hidden = f.size() > 3 && lower(f[3]) == "hidden";
            }
            if (e.name.empty()) e.name = e.id;
            if (!e.name.empty()) out.entries.push_back(e);
        }
    } else {
        for (size_t i = 0; i < lines.size(); i += 2) {
            Entry e;
            e.name = lines[i];
            if (i + 1 < lines.size()) e.desc = lines[i + 1];
            out.entries.push_back(e);
        }
    }
    if (out.entries.empty()) {
        why = "no achievements in the list";
        return false;
    }
    return true;
}

std::string List::metaValue(const std::string& key) const {
    for (const auto& m : meta) {
        if (m.first == key) return m.second;
    }
    return "";
}

bool load(const std::string& path, List& out, std::string& why) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        why = "no list at " + path;
        return false;
    }
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0 && text.size() < (4u << 20);) text.append(buf, n);
    std::fclose(fp);
    if (!parse(text, out, why)) return false;
    if (out.source.empty()) {
        const size_t slash = path.find_last_of('/');
        out.source = slash == std::string::npos ? path : path.substr(slash + 1);
    }
    return true;
}

} // namespace reflist
