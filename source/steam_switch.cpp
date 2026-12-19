// The Steam list fetch on the console: libcurl (devkitPro's switch-curl, TLS through the system's ssl service).
#include "steam.h"

#include "game_selector.h"

#include <curl/curl.h>
#include <switch.h>

#include <cstdio>
#include <ctime>

namespace steam {

namespace {

constexpr size_t kMaxBody = 16u << 20;   // the biggest community pages are a few MB

size_t onData(char* p, size_t size, size_t n, void* user) {
    std::string* body = static_cast<std::string*>(user);
    const size_t len = size * n;
    if (body->size() + len > kMaxBody) return 0;   // aborts the transfer
    body->append(p, len);
    return len;
}

bool get(const std::string& url, std::string& body, std::string& why) {
    body.clear();
    CURL* c = curl_easy_init();
    if (!c) {
        why = "curl_easy_init failed";
        return false;
    }
    char err[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_USERAGENT, "TrophyScout-list-fetcher/" APP_VERSION_STR);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");   // gzip / deflate, decoded by curl
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    const CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) {
        why = std::string("download failed (") + (err[0] ? err : curl_easy_strerror(rc)) + "): " + url;
        return false;
    }
    if (status != 200) {
        why = "HTTP " + std::to_string(status) + " from " + url;
        return false;
    }
    return true;
}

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

// Sockets (and curl's global state) only for the fetch.
struct Net {
    bool ok = false;
    Net() { ok = R_SUCCEEDED(socketInitializeDefault()) && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK; }
    ~Net() {
        curl_global_cleanup();
        socketExit();
    }
};

bool online(std::string& why) {
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) {
        why = "can't reach the network service (nifm)";
        return false;
    }
    NifmInternetConnectionStatus st {};
    const Result rc = nifmGetInternetConnectionStatus(nullptr, nullptr, &st);
    nifmExit();
    if (R_FAILED(rc) || st != NifmInternetConnectionStatus_Connected) {
        why = "the console isn't connected to the internet";
        return false;
    }
    return true;
}

} // namespace

bool searchApps(const std::string& term, std::vector<App>& out, std::string& why) {
    out.clear();
    if (!online(why)) return false;
    Net net;
    if (!net.ok) {
        why = "couldn't start the network (sockets / curl)";
        return false;
    }
    std::string body;
    if (!get(searchUrl(term), body, why)) return false;
    return parseSearch(body, out, why);
}

bool fetchApp(const App& app, const std::string& tid, std::string& out_path, std::string& summary, std::string& why) {
    if (!online(why)) return false;
    Net net;
    if (!net.ok) {
        why = "couldn't start the network (sockets / curl)";
        return false;
    }
    const std::string url = communityUrl(app.id);
    std::string page;
    if (!get(url, page, why)) return false;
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
