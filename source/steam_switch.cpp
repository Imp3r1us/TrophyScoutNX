// The Steam list fetch on the console: libcurl (devkitPro's switch-curl, TLS through the system's ssl service).
#include "steam.h"

#include "game_selector.h"

#include "net.h"

#include <switch.h>

#include <cstdio>
#include <ctime>

namespace steam {

namespace {

std::string readSmall(const std::string& path) {
    std::string out;
    if (FILE* fp = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0 && out.size() < (1u << 20);) out.append(buf, n);
        std::fclose(fp);
    }
    return out;
}

std::string utcNow() {
    const std::time_t t = std::time(nullptr);
    std::tm tm {};
    gmtime_r(&t, &tm);
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

} // namespace

bool searchApps(const std::string& term, std::vector<App>& out, std::string& why) {
    out.clear();
    if (!net::online(why)) return false;
    net::Session session;
    if (!session.ok) {
        why = "couldn't start the network (sockets / curl)";
        return false;
    }
    std::string body;
    if (!net::get(searchUrl(term), body, why)) return false;
    return parseSearch(body, out, why);
}

bool fetchApp(const App& app, const std::string& tid, std::string& out_path, std::string& summary, std::string& why) {
    if (!net::online(why)) return false;
    net::Session session;
    if (!session.ok) {
        why = "couldn't start the network (sockets / curl)";
        return false;
    }
    const std::string url = communityUrl(app.id);
    std::string page;
    if (!net::get(url, page, why)) return false;
    const std::vector<reflist::Entry> entries = parseCommunity(page);
    if (entries.empty()) {
        why = "no achievements on Steam for " + app.name + " (app " + std::to_string(app.id) + ")";
        return false;
    }
    const std::string name = app.name.empty() ? titleFromPage(page) : app.name;
    std::string maptext = readSmall(std::string(selector::kRootDir) + "/maps/" + tid + ".txt");
    if (maptext.empty()) maptext = builtinMap(tid);   // the maps shipped in TrophyScout (maps/ in the repo)
    const auto idmap = parseMap(maptext);

    out_path = std::string(selector::kListsDir) + "/" + tid + ".txt";
    // A list already there (maybe written by hand from a PS4 page) is kept as .bak.
    if (FILE* old = std::fopen(out_path.c_str(), "rb")) {
        std::fclose(old);
        const std::string bak = out_path + ".bak";
        std::remove(bak.c_str());
        std::rename(out_path.c_str(), bak.c_str());
    }
    const std::string text = listText(app.id, name, url, utcNow(), tid, entries, idmap);
    FILE* fp = std::fopen(out_path.c_str(), "wb");
    const bool ok = fp && std::fwrite(text.data(), 1, text.size(), fp) == text.size();
    if (fp) std::fclose(fp);
    if (!ok) {
        why = "can't write " + out_path;
        return false;
    }
    summary = std::to_string(entries.size()) + " achievements from Steam " + std::to_string(app.id) + " " + name +
              (idmap.empty() ? "" : " (" + std::to_string(idmap.size()) + " ids mapped)");
    return true;
}

} // namespace steam
