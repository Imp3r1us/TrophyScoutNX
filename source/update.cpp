#include "update.h"

#include "json.h"

#include <cstdlib>

namespace update {

namespace {

bool isHex64(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

unsigned long long numberOf(const json::Value* v) {
    if (!v || v->type != json::Value::Number) return 0;
    return std::strtoull(v->s.c_str(), nullptr, 10);
}

} // namespace

std::string latestUrl() { return std::string("https://api.github.com/repos/") + kRepo + "/releases/latest"; }

bool parseRelease(const std::string& body, Release& out, std::string& why) {
    out = Release();
    json::Value root;
    if (!json::parse(body, root, why) || !root.isObject()) {
        why = "GitHub's answer isn't a release (" + why + ")";
        return false;
    }
    out.tag = root.text("tag_name");
    out.version = out.tag.size() > 1 && (out.tag[0] == 'v' || out.tag[0] == 'V') ? out.tag.substr(1) : out.tag;
    if (out.version.empty()) {
        why = "the latest release has no version tag";
        return false;
    }
    if (const json::Value* assets = root.get("assets"); assets && assets->isArray()) {
        for (const json::Value& a : assets->items) {
            if (!a.isObject()) continue;
            const std::string name = a.text("name");
            const std::string url = a.text("browser_download_url");
            if (url.rfind("https://github.com/", 0) != 0) continue;   // only GitHub's own downloads
            if (name == kAsset) {
                out.nro_url = url;
                out.nro_size = numberOf(a.get("size"));
                const std::string digest = lower(a.text("digest"));
                if (digest.rfind("sha256:", 0) == 0 && isHex64(digest.substr(7))) out.sha256 = digest.substr(7);
            } else if (name == "version.json") {
                out.manifest_url = url;
            }
        }
    }
    if (out.nro_url.empty()) {
        why = "release " + out.tag + " has no " + std::string(kAsset);
        return false;
    }
    const std::string text = root.text("body");
    size_t pos = 0;
    while (pos < text.size() && out.notes.size() < 6) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("- ", 0) == 0) out.notes.push_back(line.substr(2));
    }
    return true;
}

bool parseManifest(const std::string& body, Release& r, std::string& why) {
    json::Value root;
    if (!json::parse(body, root, why) || !root.isObject()) {
        why = "version.json isn't JSON (" + why + ")";
        return false;
    }
    const json::Value* files = root.get("files");
    if (files && files->isArray()) {
        for (const json::Value& f : files->items) {
            if (!f.isObject() || f.text("path") != std::string("switch/") + kAsset) continue;
            const std::string sha = lower(f.text("sha256"));
            const unsigned long long size = numberOf(f.get("size"));
            if (!isHex64(sha) || size == 0) break;
            if (r.nro_size && size != r.nro_size) {
                why = "version.json's size for " + std::string(kAsset) + " differs from the release's";
                return false;
            }
            if (!r.sha256.empty() && r.sha256 != sha) {
                why = "version.json's SHA-256 differs from GitHub's digest";
                return false;
            }
            r.sha256 = sha;
            r.nro_size = size;
            return true;
        }
    }
    why = "version.json doesn't list switch/" + std::string(kAsset) + " with its SHA-256 and size";
    return false;
}

int compareVersions(const std::string& a_in, const std::string& b_in) {
    auto strip = [](const std::string& s) { return !s.empty() && (s[0] == 'v' || s[0] == 'V') ? s.substr(1) : s; };
    const std::string a = strip(a_in), b = strip(b_in);
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        unsigned long long x = 0, y = 0;
        while (i < a.size() && a[i] != '.') {
            if (a[i] >= '0' && a[i] <= '9') x = x * 10 + static_cast<unsigned>(a[i] - '0');
            ++i;
        }
        while (j < b.size() && b[j] != '.') {
            if (b[j] >= '0' && b[j] <= '9') y = y * 10 + static_cast<unsigned>(b[j] - '0');
            ++j;
        }
        if (x != y) return x < y ? -1 : 1;
        if (i < a.size()) ++i;
        if (j < b.size()) ++j;
    }
    return 0;
}

std::string selfPath(int argc, char* argv[]) {
    if (argc > 0 && argv && argv[0]) {
        std::string p = argv[0];
        if (p.size() > 4 && p.compare(p.size() - 4, 4, ".nro") == 0) {
            if (p.rfind("sdmc:/", 0) == 0) return p;
            if (p[0] == '/') return "sdmc:" + p;
        }
    }
    return kDefaultPath;
}

State decide(const std::string& current_version, const std::string& current_sha, const Release& r) {
    if (r.version.empty() || r.sha256.empty()) return State::Error;
    const int c = compareVersions(r.version, current_version);
    if (c > 0) return State::Available;
    if (c < 0) return State::Newer;
    return !current_sha.empty() && current_sha == r.sha256 ? State::UpToDate : State::Different;
}

std::string describe(State s, const std::string& current_version, const Release& r) {
    const std::string mb = std::to_string(r.nro_size / 1024) + " KB";
    switch (s) {
    case State::Available:
        return "Update: TrophyScout " + r.version + " is out (you have " + current_version + ", " + mb +
               "). Press ZL again to install it.";
    case State::Different:
        return "Update: release " + r.version + " is the same version as yours but a different build (a test build?). "
               "Press ZL again to install the release.";
    case State::Newer:
        return "Update: you have " + current_version + ", newer than the latest release (" + r.version + "). Nothing to do.";
    case State::UpToDate:
        return "Update: TrophyScout " + current_version + " is up to date.";
    case State::Error:
        break;
    }
    return "Update: the release " + r.tag + " has no checksum for " + std::string(kAsset) + ": not installed.";
}

std::string hex(const unsigned char* data, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += d[data[i] >> 4];
        s += d[data[i] & 15];
    }
    return s;
}

} // namespace update
