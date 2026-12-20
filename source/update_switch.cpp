// The updater on the console (update.h): GitHub's latest release, checked and swapped in like TrophyNX's.
#include "update.h"

#include "applog.h"
#include "net.h"

#include <switch.h>

#include <cstdio>

namespace update {

namespace {

const std::vector<std::string> kApiHeaders = {"Accept: application/vnd.github+json", "X-GitHub-Api-Version: 2022-11-28"};

// SHA-256 of a file, "" if it can't be read. size gets its length.
std::string fileSha(const std::string& path, unsigned long long& size) {
    size = 0;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return "";
    Sha256Context ctx;
    sha256ContextCreate(&ctx);
    static unsigned char buf[64 * 1024];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) {
        sha256ContextUpdate(&ctx, buf, n);
        size += n;
    }
    const bool bad = std::ferror(fp) != 0;
    std::fclose(fp);
    if (bad) return "";
    unsigned char h[SHA256_HASH_SIZE];
    sha256ContextGetHash(&ctx, h);
    return hex(h, sizeof(h));
}

bool exists(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp) std::fclose(fp);
    return fp != nullptr;
}

} // namespace

Check check(const std::string& self_path) {
    Check c;
    c.self = self_path;
    std::string why;
    if (!net::online(why)) {
        c.message = "Update: " + why;
        return c;
    }
    net::Session session;
    if (!session.ok) {
        c.message = "Update: couldn't start the network (sockets / curl)";
        return c;
    }
    std::string body;
    if (!net::get(latestUrl(), body, why, kApiHeaders, 1u << 20)) {
        c.message = "Update: " + (why.find("HTTP 403") != std::string::npos || why.find("HTTP 429") != std::string::npos
                                      ? "GitHub limits how often it can be asked; try again in an hour"
                                      : why);
        return c;
    }
    if (!parseRelease(body, c.release, why)) {
        c.message = "Update: " + why;
        return c;
    }
    if (!c.release.manifest_url.empty()) {
        std::string manifest;
        if (!net::get(c.release.manifest_url, manifest, why, {}, 1u << 20) || !parseManifest(manifest, c.release, why)) {
            if (c.release.sha256.empty() || why.find("differs") != std::string::npos) {
                c.message = "Update: " + why;
                return c;
            }
        }
    }
    unsigned long long have = 0;
    const std::string mine = fileSha(c.self, have);
    c.state = decide(APP_VERSION_STR, mine, c.release);
    c.message = describe(c.state, APP_VERSION_STR, c.release);
    applog::write("update: %s (latest %s, %llu bytes, sha256 %s; running %s, %llu bytes, sha256 %s)", c.message.c_str(),
                  c.release.tag.c_str(), c.release.nro_size, c.release.sha256.c_str(), c.self.c_str(), have,
                  mine.empty() ? "unreadable" : mine.c_str());
    return c;
}

bool install(const Check& c, std::string& summary) {
    if (c.state != State::Available && c.state != State::Different) {
        summary = "Update: nothing to install";
        return false;
    }
    std::string why;
    if (!net::online(why)) {
        summary = "Update: " + why + ". Nothing changed.";
        return false;
    }
    std::string data;
    {
        net::Session session;
        if (!session.ok) {
            summary = "Update: couldn't start the network (sockets / curl). Nothing changed.";
            return false;
        }
        if (!net::get(c.release.nro_url, data, why, {}, 64u << 20)) {
            summary = "Update: " + why + ". Nothing changed.";
            return false;
        }
    }
    unsigned char h[SHA256_HASH_SIZE];
    sha256CalculateHash(h, data.data(), data.size());
    if (data.size() != c.release.nro_size || hex(h, sizeof(h)) != c.release.sha256) {
        summary = "Update: the download doesn't match the release's checksum (" + std::to_string(data.size()) +
                  " bytes). Nothing changed.";
        applog::write("update: %s", summary.c_str());
        return false;
    }
    // 1. Next to the running file, checked once written.
    const std::string fresh = c.self + ".new", old = c.self + ".old";
    std::remove(fresh.c_str());
    FILE* fp = std::fopen(fresh.c_str(), "wb");
    const bool wrote = fp && std::fwrite(data.data(), 1, data.size(), fp) == data.size();
    if (fp && std::fclose(fp) != 0) fp = nullptr;
    unsigned long long size = 0;
    if (!wrote || !fp || fileSha(fresh, size) != c.release.sha256 || size != c.release.nro_size) {
        std::remove(fresh.c_str());
        summary = "Update: couldn't write " + fresh + " (SD card full or read-only?). Nothing changed.";
        applog::write("update: %s", summary.c_str());
        return false;
    }
    // 2. Swap: the old one becomes .old (FAT can't rename over a file), the new one takes its name.
    std::remove(old.c_str());
    const bool had = exists(c.self);
    if (had && std::rename(c.self.c_str(), old.c_str()) != 0) {
        std::remove(fresh.c_str());
        summary = "Update: " + c.self + " is in use and couldn't be replaced. Nothing changed.";
        applog::write("update: %s", summary.c_str());
        return false;
    }
    if (std::rename(fresh.c_str(), c.self.c_str()) != 0) {
        if (had) std::rename(old.c_str(), c.self.c_str());   // put the old one back
        std::remove(fresh.c_str());
        summary = "Update: renaming the new file failed; the old version was put back.";
        applog::write("update: %s", summary.c_str());
        return false;
    }
    if (fileSha(c.self, size) != c.release.sha256) {
        summary = "Update: " + c.self + " doesn't check out after the swap; the old version is " + old + ".";
        applog::write("update: %s", summary.c_str());
        return false;
    }
    std::remove(old.c_str());
    summary = "Updated to TrophyScout " + c.release.version + " (" + c.self + "). Press + to exit and start it again.";
    applog::write("update: %s", summary.c_str());
    return true;
}

} // namespace update
