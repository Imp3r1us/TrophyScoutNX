#include "steam.h"

#include "maps_builtin.h"

#include "json.h"

#include <cstdio>
#include <cstdlib>

namespace steam {

namespace {

bool alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}

// fetch_steam.py's clean(): no '|' (the field separator), whitespace collapsed.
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

std::string stripTags(const std::string& s) {
    std::string out;
    bool tag = false;
    for (char c : s) {
        if (c == '<') tag = true;
        else if (c == '>') tag = false;
        else if (!tag) out.push_back(c);
    }
    return trim(out);
}

} // namespace

std::string urlEncode(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (alnum(static_cast<char>(c)) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            char b[4];
            std::snprintf(b, sizeof(b), "%%%02X", c);
            out += b;
        }
    }
    return out;
}

std::string searchUrl(const std::string& term) {
    return "https://store.steampowered.com/api/storesearch/?term=" + urlEncode(term) + "&cc=us&l=english";
}

std::string communityUrl(long long appid) {
    return "https://steamcommunity.com/stats/" + std::to_string(appid) + "/achievements/?l=english";
}

std::string searchTerm(const std::string& title) {
    std::string s = title;
    for (const char* sign : {"\xE2\x84\xA2", "\xC2\xAE", "\xC2\xA9"}) replaceAll(s, sign, "");   // TM, (R), (C)
    const char* suffixes[] = {" for Nintendo Switch", " Nintendo Switch Edition", " - Nintendo Switch Edition",
                              " Nintendo Switch", " (Switch)"};
    for (const char* x : suffixes) {
        const std::string suf = x;
        if (s.size() > suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0) s.erase(s.size() - suf.size());
    }
    s = clean(s);
    while (!s.empty() && (s.back() == '-' || s.back() == ':' || s.back() == ' ')) s.pop_back();
    return s;
}

std::string norm(const std::string& s) {
    std::string out;
    bool gap = false;
    for (char c : s) {
        if (!alnum(c)) {
            gap = !out.empty();
            continue;
        }
        if (gap) out.push_back(' ');
        gap = false;
        out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c);
    }
    return out;
}

bool parseSearch(const std::string& body, std::vector<App>& out, std::string& why) {
    json::Value v;
    if (!json::parse(body, v, why)) {
        why = "Steam's search answer isn't JSON: " + why;
        return false;
    }
    const json::Value* items = v.isObject() ? v.get("items") : nullptr;
    if (!items || !items->isArray()) {
        why = "Steam's search answer has no items";
        return false;
    }
    for (const auto& it : items->items) {
        if (!it.isObject()) continue;
        const json::Value* id = it.get("id");
        if (!id || id->type != json::Value::Number) continue;
        App a;
        a.id = std::atoll(id->s.c_str());
        a.name = it.text("name");
        if (a.id > 0) out.push_back(a);
    }
    return true;
}

int pick(const std::string& term, const std::vector<App>& apps, std::string& why) {
    if (apps.empty()) {
        why = "no Steam game found for \"" + term + "\"";
        return -1;
    }
    std::vector<int> exact;
    for (size_t i = 0; i < apps.size(); ++i) {
        if (norm(apps[i].name) == norm(term)) exact.push_back(static_cast<int>(i));
    }
    if (exact.size() == 1) return exact[0];
    if (exact.empty() && apps.size() == 1) return 0;
    why = std::to_string(apps.size()) + " Steam results for \"" + term + "\" and " + std::to_string(exact.size()) +
          " exact title(s):";
    for (size_t i = 0; i < apps.size() && i < 6; ++i) why += " " + std::to_string(apps[i].id) + " " + apps[i].name + ";";
    return -1;
}

std::string titleFromPage(const std::string& page) {
    const size_t a = page.find("<title>");
    if (a == std::string::npos) return "";
    const size_t b = page.find("</title>", a);
    if (b == std::string::npos) return "";
    const std::string t = page.substr(a + 7, b - a - 7);
    const size_t x = t.find("::");
    if (x == std::string::npos) return "";
    const size_t y = t.find("::", x + 2);
    return trim(t.substr(x + 2, y == std::string::npos ? std::string::npos : y - x - 2));
}

std::vector<reflist::Entry> parseCommunity(const std::string& page) {
    std::string text = page;
    replaceAll(text, "\\\"", "\"");
    replaceAll(text, "\\\\", "\\");
    std::vector<reflist::Entry> out;
    std::vector<std::string> seen;
    const std::string start = "{\"internal_key\":";
    for (size_t at = 0; (at = text.find(start, at)) != std::string::npos;) {
        // The object ends at its "groupid":<number>} (fetch_steam.py's pattern).
        size_t g = text.find("\"groupid\":", at);
        if (g == std::string::npos) break;
        size_t e = g + 10;
        while (e < text.size() && text[e] >= '0' && text[e] <= '9') ++e;
        if (e >= text.size() || text[e] != '}') {
            at += start.size();
            continue;
        }
        const std::string obj = text.substr(at, e + 1 - at);
        at = e + 1;
        json::Value v;
        std::string why;
        if (!json::parse(obj, v, why) || !v.isObject()) continue;
        const std::string api = v.text("api_name");
        const json::Value* archived = v.get("archived");
        if (api.empty() || (archived && archived->type == json::Value::Bool && archived->b)) continue;
        bool dup = false;
        for (const auto& s : seen) dup |= s == api;
        if (dup) continue;
        seen.push_back(api);
        reflist::Entry en;
        en.id = api;
        en.name = v.text("name");
        en.desc = v.text("description");
        const json::Value* h = v.get("hidden");
        en.hidden = h && ((h->type == json::Value::Bool && h->b) || (h->type == json::Value::Number && h->s != "0"));
        out.push_back(en);
    }
    if (!out.empty()) return out;
    // Older layout: <h3>name</h3> <h5>description</h5>.
    for (size_t at = 0; (at = page.find("<h3>", at)) != std::string::npos;) {
        const size_t a_end = page.find("</h3>", at);
        if (a_end == std::string::npos) break;
        size_t h5 = a_end + 5;
        while (h5 < page.size() && static_cast<unsigned char>(page[h5]) <= ' ') ++h5;
        if (page.compare(h5, 4, "<h5>") != 0) {
            at = a_end;
            continue;
        }
        const size_t d_end = page.find("</h5>", h5);
        if (d_end == std::string::npos) break;
        reflist::Entry en;
        en.name = stripTags(page.substr(at + 4, a_end - at - 4));
        en.desc = stripTags(page.substr(h5 + 4, d_end - h5 - 4));
        if (!en.name.empty()) out.push_back(en);
        at = d_end;
    }
    return out;
}

std::string builtinMap(const std::string& tid) {
    std::string up = tid;
    for (char& c : up) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    for (const auto& m : builtin::kIdMaps)
        if (up == m.tid) return m.text;
    return "";
}

std::map<std::string, std::string> parseMap(const std::string& text) {
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string a = trim(line.substr(0, eq)), b = trim(line.substr(eq + 1));
        if (!a.empty() && !b.empty()) out[a] = b;
    }
    return out;
}

std::string listText(long long appid, const std::string& name, const std::string& url, const std::string& retrieved,
                     const std::string& tid, std::vector<reflist::Entry> entries,
                     const std::map<std::string, std::string>& idmap) {
    for (auto& e : entries) {
        const auto it = idmap.find(e.id);
        if (it != idmap.end()) e.id = it->second;
    }
    std::string t = "# TrophyScout reference list: id | name | description | hidden\n";
    t += "# source: Steam " + std::to_string(appid) + (name.empty() ? "" : " " + name) + "\n";
    t += "# url: " + url + "\n# retrieved: " + retrieved + "\n# appid: " + std::to_string(appid) + "\n";
    if (!name.empty()) t += "# title: " + clean(name) + "\n";
    if (!tid.empty()) t += "# tid: " + tid + "\n";
    if (!idmap.empty()) {
        t += "# ids: the game's own keys from maps/" + tid + ".txt (" + std::to_string(idmap.size()) + " mapped)\n";
    }
    t += "# fetched by: TrophyScout on the console\n";
    for (const auto& e : entries) {
        t += clean(e.id) + " | " + clean(e.name) + " | " + clean(e.desc) + (e.hidden ? " | hidden" : "") + "\n";
    }
    return t;
}

} // namespace steam
