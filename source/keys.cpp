#include "keys.h"

#include <cstdio>
#include <cstring>

namespace keys {

namespace {

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseHex(const std::string& s, u8* out, size_t n) {
    if (s.size() != n * 2) return false;
    for (size_t i = 0; i < n; ++i) {
        const int hi = hexVal(s[i * 2]);
        const int lo = hexVal(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<u8>((hi << 4) | lo);
    }
    return true;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

// "key_area_key_application_0a" -> 10
bool indexedName(const std::string& name, const char* prefix, int& idx) {
    const size_t n = std::strlen(prefix);
    if (name.size() != n + 2 || name.compare(0, n, prefix) != 0) return false;
    const int hi = hexVal(name[n]);
    const int lo = hexVal(name[n + 1]);
    if (hi < 0 || lo < 0) return false;
    idx = hi * 16 + lo;
    return idx < 32;
}

} // namespace

std::string hexOf(const u8* data, size_t n) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

void parseText(const std::string& text, KeySet& ks) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string line = trim(text.substr(pos, nl - pos));
        pos = nl + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = lower(trim(line.substr(0, eq)));
        const std::string value = trim(line.substr(eq + 1));

        int idx = 0;
        if (name == "header_key") {
            ks.has_header_key = parseHex(value, ks.header_key, 32);
        } else if (indexedName(name, "key_area_key_application_", idx)) {
            ks.has_key_area_key_application[idx] = parseHex(value, ks.key_area_key_application[idx].data(), 16);
        } else if (indexedName(name, "titlekek_", idx)) {
            ks.has_titlekek[idx] = parseHex(value, ks.titlekek[idx].data(), 16);
        } else if (name.size() == 32) {
            u8 rid[16];
            Key16 tk;
            if (parseHex(name, rid, 16) && parseHex(value, tk.data(), 16)) ks.title_keys[name] = tk;
        }
    }
}

bool loadFile(const std::string& path, KeySet& ks) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) text.append(buf, n);
    std::fclose(fp);
    parseText(text, ks);
    ks.loaded_from += (ks.loaded_from.empty() ? "" : ", ") + path;
    return true;
}

bool loadDefault(KeySet& ks) {
    const char* dirs[] = {"sdmc:/switch/TrophyScout/", "sdmc:/switch/", "sdmc:/"};
    for (const char* d : dirs) {
        loadFile(std::string(d) + "prod.keys", ks);
        loadFile(std::string(d) + "title.keys", ks);
    }
    return ks.has_header_key;
}

} // namespace keys
