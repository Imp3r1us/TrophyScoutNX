#include "reflist.h"

#include "analyzer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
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


// ---- Reverse search -------------------------------------------------------------------------------------------

std::string normalise(const std::string& s) {
    std::string out = " ";
    char p = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (!isAlnum(c)) {
            if (out.back() != ' ') out.push_back(' ');
            p = 0;
            continue;
        }
        if (p && out.back() != ' ') {
            const bool boundary = (isDigit(c) != isDigit(p)) || (isUpper(c) && isLower(p)) ||
                                  (isUpper(c) && isUpper(p) && i + 1 < s.size() && isLower(s[i + 1]));
            if (boundary) out.push_back(' ');
        }
        out.push_back(isUpper(c) ? static_cast<char>(c + 32) : c);
        p = c;
    }
    if (out.back() != ' ') out.push_back(' ');
    return out;
}

// Names and descriptions: words as written (no camel-case split), so "The Collector" isn't in TheCollector.
std::string plainNormalise(const std::string& s) {
    std::string out = " ";
    for (char c : s) {
        if (!isAlnum(c)) {
            if (out.back() != ' ') out.push_back(' ');
            continue;
        }
        out.push_back(isUpper(c) ? static_cast<char>(c + 32) : c);
    }
    if (out.back() != ' ') out.push_back(' ');
    return out;
}

namespace {

int symbol(char c) {
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '0' && c <= '9') return 26 + (c - '0');
    return 36;
}

size_t alnumCount(const std::string& s) {
    size_t n = 0;
    for (char c : s) n += isAlnum(c);
    return n;
}

bool hasLetter(const std::string& s) {
    for (char c : s) {
        if (isLower(c) || isUpper(c)) return true;
    }
    return false;
}

bool keyChar(char c) { return isAlnum(c) || c == '_' || c == '.' || c == '-' || c == '/' || c == ':'; }

// An identifier that reads like a key: ACH_BOSS_RUSH_NAME, achievements.boss_rush.title, BossRushName.
bool keyLike(const std::string& t) {
    if (t.size() < 4 || t.size() > 80 || !hasLetter(t)) return false;
    for (char c : t) {
        if (!keyChar(c)) return false;
    }
    if (t.find("://") != std::string::npos) return false;   // urls
    static const char* kFiles[] = {".png", ".jpg", ".jpeg", ".wav", ".ogg", ".mp3", ".json", ".txt", ".xml", ".asset",
                                   ".prefab", ".mat", ".dds", ".tga", ".bin", ".dat", ".csv", ".dll", ".cs"};
    for (const char* x : kFiles) {   // a file name is no key
        const size_t n = std::strlen(x);
        if (t.size() > n && lower(t.substr(t.size() - n)) == x) return false;
    }
    bool camel = false;
    for (size_t i = 1; i < t.size(); ++i) camel |= isLower(t[i - 1]) && isUpper(t[i]);
    return t.find('_') != std::string::npos || t.find('.') != std::string::npos || camel;
}

const char* kindRank[] = {"id", "id~", "name", "desc"};
int rank(const char* kind) {
    for (int i = 0; i < 4; ++i) {
        if (std::string(kind) == kindRank[i]) return i;
    }
    return 4;
}

} // namespace

std::string keyBeside(const std::string& hit, const std::string& neighbour) {
    // A key inside the string itself: {"id": "ACH_BOSS", "name": "Boss Rush"} / ACH_BOSS_NAME=Boss Rush.
    size_t i = 0;
    while (i < hit.size()) {
        while (i < hit.size() && !(isAlnum(hit[i]) || hit[i] == '_')) ++i;
        size_t j = i;
        while (j < hit.size() && (isAlnum(hit[j]) || hit[j] == '_' || hit[j] == '.')) ++j;
        std::string t = hit.substr(i, j - i);
        while (!t.empty() && t.back() == '.') t.pop_back();
        if (keyLike(t)) return t;
        i = j;
    }
    return keyLike(neighbour) ? neighbour : std::string();
}

std::string stripKeySuffix(const std::string& key) {
    static const std::set<std::string> kSuffix = {"name", "title", "desc", "description", "text", "label", "locked",
                                                  "unlocked", "hint", "caption", "detail", "details", "info", "header",
                                                  "body", "str", "string", "loc", "txt"};
    static const std::set<std::string> kPrefix = {"str", "loc", "txt", "text", "localization", "localisation", "ui",
                                                  "lang", "en", "english"};
    std::vector<std::string> w;
    const std::string n = normalise(key);
    size_t a = 1;
    while (a < n.size()) {
        const size_t b = n.find(' ', a);
        if (b == std::string::npos) break;
        if (b > a) w.push_back(n.substr(a, b - a));
        a = b + 1;
    }
    while (!w.empty() && kSuffix.count(w.back())) w.pop_back();
    size_t first = 0;
    while (first < w.size() && kPrefix.count(w[first])) ++first;
    std::string out;
    for (size_t k = first; k < w.size(); ++k) out += (out.empty() ? "" : "_") + w[k];
    return out;
}

Finder::Finder(const List& list) : seen_(list.entries.size()), counts_(list.entries.size(), 0) {
    next_.assign(37, -1);
    fail_.push_back(0);
    out_.emplace_back();
    for (size_t i = 0; i < list.entries.size(); ++i) {
        const Entry& e = list.entries[i];
        std::string nid;
        if (!e.id.empty()) {
            nid = normalise(e.id);
            const std::vector<std::string> w = words(e.id);   // without the noise words (ach, achievement...)
            // Inside longer strings only with two words or more: PROTECTED is in _IsUserProtected, ACH_AC13 in
            // AddProgressToAC13 is a real sighting.
            if (alnumCount(nid) >= 4) {
                whole_["i" + nid].emplace_back(i, "id");
                if (w.size() >= 2) add(i, "id", nid);
            }
            std::string spaced = " ";
            for (const auto& x : w) spaced += x + " ";
            const std::string j = joined(w);
            if (w.size() >= 2 && spaced != nid && j.size() >= 6 && hasLetter(j)) add(i, "id~", spaced);
            if (j.size() >= 6 && hasLetter(j)) joined_ids_[j].push_back(i);
        }
        const std::string nn = plainNormalise(e.name);
        const size_t name_words = static_cast<size_t>(std::count(nn.begin(), nn.end(), ' ')) - 1;
        const bool same_as_id = nn == plainNormalise(e.id);
        if (!same_as_id && alnumCount(nn) >= 6) whole_["n" + nn].emplace_back(i, "name");
        if (!same_as_id && (alnumCount(nn) >= 9 || (name_words >= 2 && alnumCount(nn) >= 6))) add(i, "name", nn);
        const std::string nd = plainNormalise(e.desc);
        if (alnumCount(nd) >= 12 && nd != nn) add(i, "desc", nd);
    }
    build();
}

void Finder::add(size_t entry, const char* kind, const std::string& norm) {
    int node = 0;
    for (char c : norm) {
        const int sym = symbol(c);
        int& nx = next_[static_cast<size_t>(node) * 37 + static_cast<size_t>(sym)];
        if (nx < 0) {
            nx = static_cast<int>(fail_.size());
            fail_.push_back(0);
            out_.emplace_back();
            next_.resize(next_.size() + 37, -1);
        }
        node = next_[static_cast<size_t>(node) * 37 + static_cast<size_t>(sym)];
    }
    out_[static_cast<size_t>(node)].push_back(static_cast<int>(patterns_.size()));
    patterns_.push_back(Pattern{entry, kind, norm.size()});
}

void Finder::build() {
    // Breadth first: fail links, then full transitions (a dense automaton).
    std::vector<int> queue;
    for (int s = 0; s < 37; ++s) {
        int& nx = next_[static_cast<size_t>(s)];
        if (nx < 0) {
            nx = 0;
        } else {
            fail_[static_cast<size_t>(nx)] = 0;
            queue.push_back(nx);
        }
    }
    for (size_t q = 0; q < queue.size(); ++q) {
        const int u = queue[q];
        const auto& fo = out_[static_cast<size_t>(fail_[static_cast<size_t>(u)])];
        out_[static_cast<size_t>(u)].insert(out_[static_cast<size_t>(u)].end(), fo.begin(), fo.end());
        for (int s = 0; s < 37; ++s) {
            const size_t at = static_cast<size_t>(u) * 37 + static_cast<size_t>(s);
            const int f = next_[static_cast<size_t>(fail_[static_cast<size_t>(u)]) * 37 + static_cast<size_t>(s)];
            if (next_[at] < 0) {
                next_[at] = f;
            } else {
                fail_[static_cast<size_t>(next_[at])] = f;
                queue.push_back(next_[at]);
            }
        }
    }
}

bool Finder::record(size_t entry, const char* kind, const std::string& s, const std::string& where, u64 offset,
                    const std::string& beside) {
    ++counts_[entry];
    auto& v = seen_[entry];
    if (v.size() >= kMaxSightings) return false;
    size_t same = 0;
    for (const auto& x : v) same += x.where == where && x.kind == kind;
    if (same >= 2) return false;   // room for other places
    RefSighting r;
    r.kind = kind;
    r.text = s.size() > 120 ? s.substr(0, 117) + "..." : s;
    r.where = where;
    r.offset = offset;
    r.beside = beside;
    v.push_back(std::move(r));
    return true;
}

void Finder::onString(const std::string& s, const std::string& where, u64 offset) {
    ++strings_;
    if (patterns_.empty() && joined_ids_.empty() && whole_.empty()) return;
    const bool same_source = where == last_where_;
    // The sightings of the last string still without a key: this one may be it (key / value pairs in a table).
    if (!pending_.empty()) {
        if (same_source && keyLike(s) && where.rfind("romfs:", 0) == 0 && where.find("global-metadata") == std::string::npos) {
            for (const auto& p : pending_) {
                auto& v = seen_[p.first];
                if (p.second < v.size() && v[p.second].beside.empty()) v[p.second].beside = s;
            }
        }
        pending_.clear();
    }

    // Best kind per entry in this string.
    std::map<size_t, const char*> hits;
    auto hit = [&](size_t e, const char* kind) {
        auto it = hits.find(e);
        if (it == hits.end() || rank(kind) < rank(it->second)) hits[e] = kind;
    };
    // Ids are searched in the string's words split like identifiers (camel case, digits), names and descriptions in
    // its words as written. Identifiers take the id's bare words; prose (with spaces) takes names and descriptions:
    // "In Deep" is not in EffectScaleInDeepSea. A format (ACHIEVEMENT_%02d) names no achievement.
    const std::string n = normalise(s);
    const bool identifier = s.find(' ') == std::string::npos;
    const bool format = s.find('%') != std::string::npos;
    int node = 0;
    for (size_t i = 0; i < n.size(); ++i) {
        node = next_[static_cast<size_t>(node) * 37 + static_cast<size_t>(symbol(n[i]))];
        for (int pi : out_[static_cast<size_t>(node)]) {
            const Pattern& p = patterns_[static_cast<size_t>(pi)];
            if (p.kind[0] != 'i') continue;
            // ACH_BOSS is not ACH_BOSS_2: an id followed by a number is another one.
            if (format || (i + 1 < n.size() && isDigit(n[i + 1]))) continue;
            if (p.kind[2] == '~' && !identifier) continue;
            hit(p.entry, p.kind);
        }
    }
    const std::string plain = plainNormalise(s);
    if (!identifier) {
        node = 0;
        for (size_t i = 0; i < plain.size(); ++i) {
            node = next_[static_cast<size_t>(node) * 37 + static_cast<size_t>(symbol(plain[i]))];
            for (int pi : out_[static_cast<size_t>(node)]) {
                const Pattern& p = patterns_[static_cast<size_t>(pi)];
                if (p.kind[0] == 'i') continue;
                // Most of the string: a name, or a line of a table (key = name); not a word of a long message
                // ("The End?" in "...to the end of the destination array").
                if (plain.size() > std::max<size_t>(3 * p.len, p.len + 40)) continue;
                hit(p.entry, p.kind);
            }
        }
    }
    for (const std::string& key : {"i" + n, "n" + plain}) {
        const auto w = whole_.find(key);
        if (w == whole_.end()) continue;
        for (const auto& x : w->second) hit(x.first, x.second);
    }
    if (s.size() <= 80 && identifier && !joined_ids_.empty()) {
        const auto it = joined_ids_.find(joined(words(s)));
        if (it != joined_ids_.end()) {
            for (size_t e : it->second) hit(e, "id~");
        }
    }
    for (const auto& h : hits) {
        std::string beside;
        const bool text = h.second[0] != 'i' && !identifier;   // an identifier spelling the name is no key beside it
        // A neighbour only in the game's own files (tables of keys and texts); main's strings are packed together
        // whatever they belong to, and so are the metadata's.
        const bool table = where.rfind("romfs:", 0) == 0 && where.find("global-metadata") == std::string::npos;
        if (text) beside = keyBeside(s, same_source && table ? last_ : std::string());
        if (record(h.first, h.second, s, where, offset, beside) && text && beside.empty()) {
            pending_.emplace_back(h.first, seen_[h.first].size() - 1);
        }
    }
    last_ = s.size() <= 80 ? s : std::string();
    last_where_ = where;
}

size_t Finder::entriesSeen() const {
    size_t n = 0;
    for (size_t c : counts_) n += c > 0;
    return n;
}

namespace {

// Copies the finder's sightings into a.reference, picks each entry's key (the identifier most often beside its name /
// description), and matches unmatched entries to unmatched found names through it. Returns how many it matched.
size_t applySightings(const Finder& f, const std::vector<std::string>& found, Analysis& a) {
    std::set<std::string> used;
    for (const auto& r : a.reference) {
        if (!r.found.empty()) used.insert(r.found);
    }
    size_t linked = 0;
    for (size_t i = 0; i < a.reference.size(); ++i) {
        RefAchievement& r = a.reference[i];
        r.seen = f.sightings(i);
        r.seen_count = f.count(i);
        std::map<std::string, int> keys;
        for (const auto& s : r.seen) {
            if (!s.beside.empty()) ++keys[s.beside];
        }
        int best = 0;
        for (const auto& k : keys) {
            if (k.second > best) best = k.second, r.key = k.first;
        }
        if (!r.found.empty()) continue;
        for (const auto& k : keys) {
            const std::string stripped = stripKeySuffix(k.first);
            const std::string want = joined(words(stripped));
            if (want.size() < 3) continue;
            for (const auto& name : found) {
                if (used.count(name) || joined(words(name)) != want) continue;
                r.found = name;
                r.how = "text";
                r.key = k.first;
                used.insert(name);
                ++linked;
                break;
            }
            if (!r.found.empty()) break;
        }
    }
    return linked;
}

} // namespace

size_t apply(const List& list, Analysis& a, const Finder* finder) {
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
    if (finder) n += applySightings(*finder, found, a);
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

std::vector<int> forValues(const std::vector<RefAchievement>& ref, const std::vector<long long>& values, bool sony,
                           std::string& how) {
    how.clear();
    std::vector<int> out(values.size(), -1);
    if (ref.empty() || values.empty()) return out;
    size_t with_id = 0;
    std::vector<std::string> ids;
    for (const auto& x : ref) {
        with_id += !x.id.empty();
        ids.push_back(x.id);
    }
    if (with_id == ref.size()) {
        out = byNumber(ids, values);
        for (int i : out) {
            if (i >= 0) how = "number";
        }
        if (!how.empty() || !sony) return out;
        // A Sony hook whose range isn't known (64 default slots) and a PSN list (TROPHY_<n>, n = the PSN number):
        // trophy n is slot n, as long as the hook has a slot for nearly every trophy.
        std::vector<long long> num(ids.size(), -1);
        for (size_t i = 0; i < ids.size(); ++i) {
            const std::string& id = ids[i];
            if (id.rfind("TROPHY_", 0) != 0 || id.size() == 7 || id.size() > 13 ||
                id.find_first_not_of("0123456789", 7) != std::string::npos) return out;
            num[i] = std::stoll(id.substr(7));
        }
        size_t hits = 0;
        for (size_t k = 0; k < values.size(); ++k) {
            const auto it = std::find(num.begin(), num.end(), values[k]);
            if (it == num.end() || std::count(num.begin(), num.end(), values[k]) != 1) continue;
            out[k] = static_cast<int>(it - num.begin());
            ++hits;
        }
        if (hits * 10 < ids.size() * 9) {
            std::fill(out.begin(), out.end(), -1);
            return out;
        }
        how = "PSN trophy number";
        return out;
    }
    if (!sony || with_id != 0) return out;
    // Sony ids 0..N-1 (0 = the Platinum, never passed). Only consecutive ids from 0, as Sony numbers them.
    for (size_t k = 0; k < values.size(); ++k) {
        if (values[k] != static_cast<long long>(k)) return out;
    }
    const size_t n = values.size();
    const long long skip = ref.size() == n ? 0 : ref.size() + 1 == n ? 1 : -1;
    if (skip < 0) return out;
    for (size_t k = static_cast<size_t>(skip); k < n; ++k) out[k] = static_cast<int>(k - static_cast<size_t>(skip));
    how = skip ? "position (no Platinum in the list)" : "position (Platinum first)";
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
