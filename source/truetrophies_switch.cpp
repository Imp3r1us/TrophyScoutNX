// TrueTrophies on the console: the sitemap's game pages (kept on the SD card for 30 days, so the 4.7 MB sitemap is
// read once a month at most) and up to 4 trophy pages per game, through libcurl (net.h).
#include "truetrophies.h"

#include "game_selector.h"
#include "net.h"

#include <cstdio>
#include <ctime>
#include <sys/stat.h>

namespace truetrophies {

namespace {

constexpr long kCacheSeconds = 30L * 24 * 3600;
constexpr size_t kMaxPages = 4;

std::string utcNow() {
    const std::time_t t = std::time(nullptr);
    std::tm tm {};
    gmtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

std::string cachePath() { return std::string(selector::kRootDir) + "/cache/truetrophies_games.txt"; }

// The cached paths, when the file is less than 30 days old (its first line: "# retrieved <unix time>").
bool readCache(std::vector<std::string>& out) {
    FILE* fp = std::fopen(cachePath().c_str(), "rb");
    if (!fp) return false;
    char line[512];
    bool fresh = false;
    if (std::fgets(line, sizeof(line), fp)) {
        long long when = 0;
        fresh = std::sscanf(line, "# retrieved %lld", &when) == 1 && std::time(nullptr) - when < kCacheSeconds &&
                std::time(nullptr) >= when;
    }
    while (fresh && std::fgets(line, sizeof(line), fp)) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (!s.empty()) out.push_back(s);
    }
    std::fclose(fp);
    return fresh && !out.empty();
}

void writeCache(const std::vector<std::string>& paths) {
    mkdir((std::string(selector::kRootDir) + "/cache").c_str(), 0777);
    FILE* fp = std::fopen(cachePath().c_str(), "wb");
    if (!fp) return;
    std::fprintf(fp, "# retrieved %lld\n", static_cast<long long>(std::time(nullptr)));
    for (const auto& p : paths) std::fprintf(fp, "%s\n", p.c_str());
    std::fclose(fp);
}

} // namespace

bool fetchList(const std::string& switch_title, const std::string& tid, size_t slots, const Keys* keys,
               std::string& out_path, std::string& summary, std::string& why) {
    if (!net::online(why)) return false;
    net::Session session;
    if (!session.ok) {
        why = "couldn't start the network (sockets / curl)";
        return false;
    }
    std::vector<std::string> paths;
    if (!readCache(paths)) {
        paths.clear();
        std::string xml;
        if (!net::get(kSitemapUrl, xml, why, {}, 32u << 20)) {
            why = "TrueTrophies' game list: " + why;
            return false;
        }
        paths = pathsFromSitemap(xml);
        if (paths.empty()) {
            why = "TrueTrophies' game list has no game pages (the site changed?)";
            return false;
        }
        writeCache(paths);
    }
    const std::vector<Page> pages = candidates(paths, switch_title);
    if (pages.empty()) {
        why = "no TrueTrophies page is named \"" + switch_title + "\"";
        return false;
    }
    std::string tried;
    for (size_t i = 0; i < pages.size() && i < kMaxPages; ++i) {
        std::string html, err;
        if (!net::get(pageUrl(pages[i].path), html, err)) {
            tried += (tried.empty() ? "" : ", ") + pages[i].path + " (" + err + ")";
            continue;
        }
        std::vector<reflist::Entry> entries = parseTrophies(html);
        if (keys ? !rekey(entries, *keys) : !fits(entries.size(), slots)) {
            tried += (tried.empty() ? "" : ", ") + pages[i].path + " (" + std::to_string(entries.size()) + " trophies)";
            continue;
        }
        out_path = std::string(selector::kListsDir) + "/" + tid + ".txt";
        if (FILE* old = std::fopen(out_path.c_str(), "rb")) {   // a list already there is kept as .bak
            std::fclose(old);
            const std::string bak = out_path + ".bak";
            std::remove(bak.c_str());
            std::rename(out_path.c_str(), bak.c_str());
        }
        const std::string t = listText(pages[i].path, utcNow(), tid, entries, keys);
        FILE* fp = std::fopen(out_path.c_str(), "wb");
        const bool ok = fp && std::fwrite(t.data(), 1, t.size(), fp) == t.size();
        if (fp) std::fclose(fp);
        if (!ok) {
            why = "can't write " + out_path;
            return false;
        }
        summary = std::to_string(entries.size()) + " trophies from TrueTrophies " + pages[i].path;
        return true;
    }
    why = "no TrueTrophies page of \"" + switch_title + "\" has " + std::to_string(slots) + " trophies: " + tried;
    return false;
}

} // namespace truetrophies
