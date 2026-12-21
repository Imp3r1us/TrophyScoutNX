#include "truetrophies.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace truetrophies {

const char* const kSitemapUrl = "https://www.truetrophies.com/sitemapgameitems.xml";

namespace {

const char* const kHost = "https://www.truetrophies.com";

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}

// No '|' (the list's field separator), whitespace collapsed.
std::string clean(const std::string& in) {
    std::string out;
    bool space = false;
    for (char c : in) {
        if (c == '|') c = '/';
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = !out.empty();
            continue;
        }
        if (space) out.push_back(' ');
        space = false;
        out.push_back(c);
    }
    return out;
}

void utf8(std::string& out, unsigned long cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x110000) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// Tags dropped (<br> as a space), entities decoded.
std::string text(const std::string& html) {
    std::string out;
    for (size_t i = 0; i < html.size();) {
        const char c = html[i];
        if (c == '<') {
            const size_t e = html.find('>', i);
            if (e == std::string::npos) break;
            out.push_back(' ');
            i = e + 1;
        } else if (c == '&') {
            const size_t e = html.find(';', i);
            if (e == std::string::npos || e - i > 10) {
                out.push_back(c);
                ++i;
                continue;
            }
            const std::string ent = html.substr(i + 1, e - i - 1);
            if (ent == "amp") out.push_back('&');
            else if (ent == "lt") out.push_back('<');
            else if (ent == "gt") out.push_back('>');
            else if (ent == "quot") out.push_back('"');
            else if (ent == "apos") out.push_back('\'');
            else if (ent == "nbsp") out.push_back(' ');
            else if (!ent.empty() && ent[0] == '#') {
                const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
                utf8(out, std::strtoul(ent.c_str() + (hex ? 2 : 1), nullptr, hex ? 16 : 10));
            } else {
                out += html.substr(i, e - i + 1);
            }
            i = e + 1;
        } else {
            out.push_back(c);
            ++i;
        }
    }
    return trim(clean(out));
}

bool oneOf(const std::string& w, std::initializer_list<const char*> words) {
    for (const char* x : words) {
        if (w == x) return true;
    }
    return false;
}

} // namespace

std::string pageUrl(const std::string& path) { return kHost + path; }

std::vector<std::string> pathsFromSitemap(const std::string& xml) {
    std::vector<std::string> out;
    for (size_t at = xml.find("<loc>"); at != std::string::npos; at = xml.find("<loc>", at + 5)) {
        const size_t e = xml.find("</loc>", at);
        if (e == std::string::npos) break;
        std::string url = trim(xml.substr(at + 5, e - at - 5));
        if (url.compare(0, std::strlen(kHost), kHost) == 0) url = url.substr(std::strlen(kHost));
        if (url.compare(0, 6, "/game/") == 0 && url.size() > 15 && url.compare(url.size() - 9, 9, "/trophies") == 0) {
            out.push_back(url);
        }
    }
    return out;
}

std::string key(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c + 32));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
    }
    return out;
}

std::vector<Page> candidates(const std::vector<std::string>& paths, const std::string& switch_title) {
    std::string title = switch_title;
    for (const char* sign : {"\xE2\x84\xA2", "\xC2\xAE", "\xC2\xA9"}) {   // TM, (R), (C)
        for (size_t at; (at = title.find(sign)) != std::string::npos;) title.erase(at, std::strlen(sign));
    }
    for (const char* suf : {" for Nintendo Switch", " Nintendo Switch Edition", " Nintendo Switch"}) {
        const size_t n = std::strlen(suf);
        if (title.size() > n && title.compare(title.size() - n, n, suf) == 0) title.erase(title.size() - n);
    }
    const std::string want = key(title);
    std::vector<Page> out;
    if (want.size() < 3) return out;
    for (const auto& path : paths) {
        std::vector<std::string> words;   // the slug's words
        const std::string slug = path.substr(6, path.size() - 6 - 9);
        for (size_t b = 0; b <= slug.size();) {
            size_t e = slug.find('-', b);
            if (e == std::string::npos) e = slug.size();
            if (e > b) words.push_back(slug.substr(b, e - b));
            b = e + 1;
        }
        Page p;
        p.path = path;
        // Platform and region words come last ("Persona-4-Golden-Japanese-Vita").
        while (words.size() > 1) {
            const std::string& w = words.back();
            if (p.platform.empty() && p.region.empty() && oneOf(w, {"PS3", "PS4", "PS5", "Vita"})) p.platform = w;
            else if (p.region.empty() && oneOf(w, {"European", "Asian", "Japanese", "Korean", "Chinese", "NA", "EU", "JP"})) p.region = w;
            else break;
            words.pop_back();
        }
        std::string name;
        for (const auto& w : words) name += w;
        const std::string k = key(name);
        int extra = -1;   // 0: the exact title, 1: + Remastered / HD...
        if (k == want) {
            extra = 0;
        } else if (k.compare(0, want.size(), want) == 0) {
            const std::string rest = k.substr(want.size());
            if (oneOf(rest, {"remastered", "hd", "remaster", "definitiveedition", "completeedition", "goldenedition",
                             "deluxeedition", "gameoftheyearedition"})) extra = 1;
        }
        if (extra < 0) continue;
        const int region = p.region.empty() ? 0 : p.region == "European" ? 1 : p.region == "Asian" ? 2 : 3;
        p.rank = extra * 10 + region;
        out.push_back(p);
    }
    std::stable_sort(out.begin(), out.end(), [](const Page& a, const Page& b) { return a.rank < b.rank; });
    return out;
}

std::vector<reflist::Entry> parseTrophies(const std::string& html) {
    std::vector<reflist::Entry> out;
    static const char kItem[] = "<li style=\"--t:";
    for (size_t at = html.find(kItem); at != std::string::npos; at = html.find(kItem, at + 1)) {
        const size_t li_end = html.find("</li>", at);
        if (li_end == std::string::npos) break;
        const std::string li = html.substr(at, li_end - at);
        const long number = std::strtol(li.c_str() + std::strlen(kItem), nullptr, 10);
        const size_t a = li.find("class=\"title\"");
        if (a == std::string::npos || number < 0 || number > 9999) continue;
        const size_t a_gt = li.find('>', a), a_end = li.find("</a>", a);
        if (a_gt == std::string::npos || a_end == std::string::npos || a_end < a_gt) continue;
        reflist::Entry e;
        e.name = text(li.substr(a_gt + 1, a_end - a_gt - 1));
        const size_t p = li.find("<p", a_end);
        if (p != std::string::npos) {
            const size_t p_gt = li.find('>', p), p_end = li.find("</p>", p);
            if (p_gt != std::string::npos && p_end != std::string::npos && p_end > p_gt) {
                e.hidden = li.substr(p, p_gt - p).find("Secret") != std::string::npos;
                e.desc = text(li.substr(p_gt + 1, p_end - p_gt - 1));
            }
        }
        if (e.name.empty()) continue;
        char id[24];
        std::snprintf(id, sizeof(id), "TROPHY_%03ld", number);
        e.id = id;
        if (std::any_of(out.begin(), out.end(), [&](const reflist::Entry& x) { return x.id == e.id; })) continue;
        out.push_back(e);
    }
    return out;
}

bool rekey(std::vector<reflist::Entry>& entries, const Keys& keys) {
    const size_t n = keys.order.size();
    if (n == 0 || (entries.size() != n && entries.size() != n + 1)) return false;
    std::vector<reflist::Entry> out = entries;
    const bool numbered = keys.numbers.size() == n &&
                          std::all_of(keys.numbers.begin(), keys.numbers.end(), [](int x) { return x >= 0; });
    for (size_t k = 0; k < n; ++k) {
        size_t at = entries.size();
        if (numbered) {
            char id[24];
            std::snprintf(id, sizeof(id), "TROPHY_%03d", keys.numbers[k]);
            for (size_t i = 0; i < entries.size(); ++i) {
                if (entries[i].id == id) at = i;
            }
        } else {
            at = k + (entries.size() - n);   // the Platinum first when the page has one more
        }
        if (at >= entries.size() || out[at].id.rfind("TROPHY_", 0) != 0) return false;   // missing or taken twice
        out[at].id = keys.order[k];
    }
    entries = out;
    return true;
}

std::string listText(const std::string& path, const std::string& retrieved, const std::string& tid,
                     const std::vector<reflist::Entry>& entries, const Keys* keys) {
    std::string slug = path.size() > 15 ? path.substr(6, path.size() - 15) : path;
    std::string t = "# TrophyScout reference list: id | name | description | hidden\n";
    t += "# source: TrueTrophies " + slug + "\n";
    t += "# url: " + pageUrl(path) + "\n# retrieved: " + retrieved + "\n";
    if (!tid.empty()) t += "# tid: " + tid + "\n";
    if (keys) {
        t += "# ids: the game's own keys" + (keys->from.empty() ? std::string() : " (order from " + keys->from + ")") +
             (!keys->numbers.empty() && keys->numbers[0] >= 0 ? ", by PSN number" : ", by position") +
             "; TROPHY_<n> = the trophy's PSN number\n";
    } else {
        t += "# ids: TROPHY_<n> = the trophy's PSN number (the page's order, the Platinum first)\n";
    }
    t += "# fetched by: TrophyScout on the console\n";
    for (const auto& e : entries) {
        t += clean(e.id) + " | " + clean(e.name) + " | " + clean(e.desc) + (e.hidden ? " | hidden" : "") + "\n";
    }
    return t;
}

bool fits(size_t entries, size_t slots) {
    if (entries == 0) return false;
    return slots == 0 || entries == slots || entries + 1 == slots;
}

} // namespace truetrophies
