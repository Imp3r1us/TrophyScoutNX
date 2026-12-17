#include "saves.h"

#include "discover.h"
#include "providers.h"
#include "report.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace scout {

namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

std::string hexAt(const std::string& b, size_t from, size_t to) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string o;
    for (size_t i = from; i < to && i < b.size(); ++i) {
        if (!o.empty()) o += ' ';
        o += kHex[static_cast<unsigned char>(b[i]) >> 4];
        o += kHex[static_cast<unsigned char>(b[i]) & 15];
    }
    return o;
}

std::string offsetText(size_t off) {
    char t[24];
    std::snprintf(t, sizeof(t), "0x%04zX", off);
    return t;
}

u32 rd32(const std::string& b, size_t at, bool big) {
    u32 v = 0;
    for (int i = 0; i < 4; ++i) {
        const u32 x = static_cast<unsigned char>(b[at + i]);
        v |= big ? x << (8 * (3 - i)) : x << (8 * i);
    }
    return v;
}

bool isIdle(const std::string& event) {
    std::string e;
    for (char c : event) e += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e == "idle" || e == "none" || e == "nothing";
}

// Category of a numeric series (one value per snapshot).
void classify(SaveField& f, const std::vector<double>& v, bool is_float) {
    f.transitions = v.size() ? v.size() - 1 : 0;
    f.changed = 0;
    bool up = true, all01 = true, ts = true, bigspan = false;
    double lo = v.empty() ? 0 : v[0], hi = lo, min_delta = 1e300;
    for (size_t i = 0; i < v.size(); ++i) {
        all01 = all01 && (v[i] == 0 || v[i] == 1);
        ts = ts && ((v[i] >= 1.42e9 && v[i] <= 2.2e9) || (v[i] >= 1.42e12 && v[i] <= 2.2e12));
        lo = std::min(lo, v[i]);
        hi = std::max(hi, v[i]);
        if (i) {
            if (v[i] != v[i - 1]) ++f.changed;
            if (v[i] < v[i - 1]) up = false;
            if (v[i] != v[i - 1]) min_delta = std::min(min_delta, std::fabs(v[i] - v[i - 1]));
        }
    }
    bigspan = hi - lo > 16777216.0;
    const bool every = f.transitions && f.changed == f.transitions;
    if (all01 && !is_float) f.category = "boolean_flag";
    else if (ts) f.category = "timestamp_like";
    else if (up && every && (is_float || (v.size() >= 3 && min_delta >= 30))) f.category = "playtime_like";
    else if (up && !is_float && hi < 1e6) f.category = "counter";
    else if (every && !up && bigspan) f.category = "checksum_like";
    else f.category = "value";
    f.noise = f.category == "timestamp_like" || f.category == "playtime_like" || f.category == "checksum_like";
}

std::string num(double d, bool is_float) {
    char t[48];
    if (is_float) std::snprintf(t, sizeof(t), "%g", d);
    else std::snprintf(t, sizeof(t), "%.0f", d);
    return t;
}

bool plausibleFloat(u32 bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    if (!std::isfinite(f)) return false;
    const float a = std::fabs(f);
    return a == 0 || (a >= 1e-3f && a <= 1e7f && a != std::floor(a));
}

void flatten(const json::Value& v, const std::string& path, std::map<std::string, std::pair<std::string, std::string>>& out) {
    switch (v.type) {
    case json::Value::Object:
        for (const auto& m : v.members) flatten(m.second, path.empty() ? m.first : path + "." + m.first, out);
        break;
    case json::Value::Array:
        for (size_t i = 0; i < v.items.size() && i < 4096; ++i) flatten(v.items[i], path + "[" + std::to_string(i) + "]", out);
        break;
    case json::Value::Number:
        out[path] = {"number", v.s};
        break;
    case json::Value::Bool:
        out[path] = {"bool", v.b ? "true" : "false"};
        break;
    case json::Value::String:
        if (v.s.size() <= 64) out[path] = {"string", v.s};
        break;
    default:
        out[path] = {"null", "null"};
        break;
    }
}

void keyValues(const std::string& text, std::map<std::string, std::pair<std::string, std::string>>& out) {
    std::string section;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string l = trim(text.substr(pos, nl - pos));
        pos = nl + 1;
        if (l.empty() || l[0] == '#' || l[0] == ';') continue;
        if (l.front() == '[' && l.back() == ']') {
            section = l.substr(1, l.size() - 2) + ".";
            continue;
        }
        size_t c = l.find('=');
        if (c == std::string::npos) c = l.find(':');
        if (c == std::string::npos || c == 0) continue;
        std::string val = trim(l.substr(c + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') val = val.substr(1, val.size() - 2);
        char* end = nullptr;
        std::strtod(val.c_str(), &end);
        const bool number = !val.empty() && end && *end == 0;
        out[section + trim(l.substr(0, c))] = {number ? "number" : (val == "true" || val == "false") ? "bool" : "string", val};
    }
}

} // namespace

double entropy(const std::string& b) {
    if (b.empty()) return 0;
    size_t count[256] = {};
    for (unsigned char c : b) ++count[c];
    double h = 0;
    for (size_t c : count) {
        if (!c) continue;
        const double p = static_cast<double>(c) / b.size();
        h -= p * std::log2(p);
    }
    return h;
}

std::string detectFormat(const std::string& b, std::string& limitation) {
    limitation.clear();
    const auto u = [&](size_t i) { return i < b.size() ? static_cast<unsigned char>(b[i]) : 0u; };
    if (b.empty()) return "empty";
    if (u(0) == 0x1F && u(1) == 0x8B) {
        limitation = "gzip-compressed: this tool links no decompressor; add the decompressed file (gzip -dc) as the snapshot";
        return "gzip";
    }
    if (u(0) == 0x28 && u(1) == 0xB5 && u(2) == 0x2F && u(3) == 0xFD) {
        limitation = "zstd-compressed: add the decompressed file (zstd -d) as the snapshot";
        return "zstd";
    }
    if (u(0) == 0x04 && u(1) == 0x22 && u(2) == 0x4D && u(3) == 0x18) {
        limitation = "LZ4 frame: add the decompressed file (lz4 -d) as the snapshot";
        return "lz4";
    }
    if (u(0) == 'P' && u(1) == 'K' && u(2) == 3 && u(3) == 4) {
        limitation = "zip archive: extract it and add the files as the snapshot";
        return "zip";
    }
    if (u(0) == 0x78 && (u(0) * 256 + u(1)) % 31 == 0 && (u(1) == 0x01 || u(1) == 0x5E || u(1) == 0x9C || u(1) == 0xDA)) {
        limitation = "zlib-compressed: add the inflated file as the snapshot";
        return "zlib";
    }
    if (b.compare(0, 4, "GVAS") == 0) {
        limitation = "Unreal GVAS: compared as raw words; property-level parsing is TrophyNX's gvas reader (not in this repo)";
        return "gvas";
    }
    if (b.size() > 17 && u(0) == 0 && u(1) == 1 && u(5) == 0xFF && u(6) == 0xFF && u(7) == 0xFF && u(8) == 0xFF) {
        limitation = ".NET BinaryFormatter (NRBF): compared as raw words; record-level parsing is TrophyNX's nrbf reader";
        return "nrbf";
    }
    size_t i = 0;
    if (b.size() >= 3 && u(0) == 0xEF && u(1) == 0xBB && u(2) == 0xBF) i = 3;
    while (i < b.size() && std::isspace(u(i))) ++i;
    if (i < b.size() && (b[i] == '{' || b[i] == '[')) {
        json::Value v;
        std::string why;
        if (json::parse(b.substr(i), v, why)) return "json";
    }
    size_t printable = 0;
    for (unsigned char c : b) printable += (c >= 0x20 && c < 0x7F) || c == '\n' || c == '\r' || c == '\t' || c >= 0x80;
    if (printable * 100 >= b.size() * 97) return "text";
    const double h = entropy(b);
    if (b.size() >= 256 && h >= 7.2) {
        char t[200];
        std::snprintf(t, sizeof(t),
                      "high entropy (%.2f bits/byte): looks encrypted or compressed; needs the game's documented export "
                      "or a supported decryption, so it is not read as raw values",
                      h);
        limitation = t;
        return "high_entropy";
    }
    return "binary";
}

std::vector<SaveField> diffBinary(const std::string& file, const std::vector<std::string>& v) {
    std::vector<SaveField> out;
    if (v.size() < 2) return out;
    size_t len = v[0].size();
    for (const auto& x : v) len = std::min(len, x.size());
    const size_t words = len / 4;
    std::vector<bool> changed(words, false);
    for (size_t w = 0; w < words; ++w) {
        for (size_t k = 1; k < v.size() && !changed[w]; ++k) changed[w] = std::memcmp(v[k].data() + w * 4, v[k - 1].data() + w * 4, 4) != 0;
    }
    for (size_t w = 0; w < words;) {
        if (!changed[w]) {
            ++w;
            continue;
        }
        size_t e = w;
        while (e < words && changed[e]) ++e;
        const size_t n = e - w, off = w * 4;
        SaveField base;
        base.file = file;
        base.context = hexAt(v[0], off >= 8 ? off - 8 : 0, std::min(len, off + n * 4 + 8));
        if (n >= 8) {   // a rewritten block: encrypted part, hash, compressed chunk
            SaveField f = base;
            f.location = offsetText(off) + "+" + std::to_string(n * 4);
            f.type = "block";
            f.endianness = "n/a";
            f.transitions = v.size() - 1;
            for (size_t k = 1; k < v.size(); ++k) f.changed += v[k].compare(off, n * 4, v[k - 1], off, n * 4) != 0;
            for (const auto& x : v) f.values.push_back(std::to_string(static_cast<unsigned long long>(fnv1a64(x.substr(off, n * 4)) & 0xFFFFFFFF)));
            f.category = f.changed == f.transitions && entropy(v.back().substr(off, n * 4)) > 4.5 ? "checksum_like" : "value";
            f.noise = f.category == "checksum_like";
            out.push_back(f);
            w = e;
            continue;
        }
        // A u64 timestamp across two words?
        if (n == 2) {
            std::vector<double> d;
            for (const auto& x : v) d.push_back(static_cast<double>(rd32(x, off, false)) + 4294967296.0 * rd32(x, off + 4, false));
            SaveField f = base;
            classify(f, d, false);
            if (f.category == "timestamp_like") {
                f.location = offsetText(off);
                f.type = "u64";
                f.endianness = "little";
                for (double x : d) f.values.push_back(num(x, false));
                out.push_back(f);
                w = e;
                continue;
            }
        }
        for (size_t k = w; k < e; ++k) {
            const size_t o = k * 4;
            int bytes = 0, which = 0;
            for (int b = 0; b < 4; ++b) {
                bool diff = false;
                for (size_t s = 1; s < v.size(); ++s) diff = diff || v[s][o + b] != v[s - 1][o + b];
                if (diff) {
                    ++bytes;
                    which = b;
                }
            }
            SaveField f = base;
            std::vector<double> d;
            bool is_float = false;
            // Only the last byte of a word whose other bytes stay zero: the low byte of a big-endian u32.
            bool rest_zero = bytes == 1 && which == 3;
            for (size_t s = 0; rest_zero && s < v.size(); ++s) rest_zero = !v[s][o] && !v[s][o + 1] && !v[s][o + 2];
            if (bytes == 1 && !rest_zero) {
                // One byte: a flag, a bitfield (bits only ever set) or a small value.
                f.location = offsetText(o + which);
                f.type = "u8";
                f.endianness = "n/a";
                bool only_sets = true;
                for (size_t s = 0; s < v.size(); ++s) {
                    const unsigned c = static_cast<unsigned char>(v[s][o + which]);
                    d.push_back(c);
                    if (s) only_sets = only_sets && (c & static_cast<unsigned char>(v[s - 1][o + which])) == static_cast<unsigned char>(v[s - 1][o + which]);
                }
                classify(f, d, false);
                if (f.category != "boolean_flag" && only_sets) f.category = "bitfield";
                for (double x : d) {
                    char t[16];
                    std::snprintf(t, sizeof(t), "0x%02X", static_cast<unsigned>(x));
                    f.values.push_back(t);
                }
            } else {
                // A word: little endian unless only the big-endian reading gives small numbers; f32 when it reads
                // as fractions and the integer reading is huge.
                std::vector<double> le, be;
                bool floats = true;
                for (const auto& x : v) {
                    le.push_back(rd32(x, o, false));
                    be.push_back(rd32(x, o, true));
                    floats = floats && plausibleFloat(rd32(x, o, false));
                }
                const double mle = *std::max_element(le.begin(), le.end()), mbe = *std::max_element(be.begin(), be.end());
                f.location = offsetText(o);
                if (floats && mle > 1e6) {
                    is_float = true;
                    f.type = "f32";
                    f.endianness = "little";
                    for (const auto& x : v) {
                        float fl;
                        const u32 bits = rd32(x, o, false);
                        std::memcpy(&fl, &bits, 4);
                        d.push_back(fl);
                    }
                } else if (mbe < 65536 && mle >= 16777216) {
                    f.type = "u32";
                    f.endianness = "big";
                    d = be;
                } else {
                    f.type = "u32";
                    f.endianness = "little";
                    d = le;
                }
                classify(f, d, is_float);
                for (double x : d) f.values.push_back(num(x, is_float));
            }
            out.push_back(f);
        }
        w = e;
    }
    return out;
}

std::vector<SaveField> diffKeyed(const std::string& file, const std::vector<std::string>& v, bool json_format) {
    std::vector<std::map<std::string, std::pair<std::string, std::string>>> maps(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        if (json_format) {
            json::Value root;
            std::string why;
            size_t s = 0;
            while (s < v[i].size() && (std::isspace(static_cast<unsigned char>(v[i][s])) || static_cast<unsigned char>(v[i][s]) >= 0x80)) ++s;
            if (json::parse(v[i].substr(s), root, why)) flatten(root, "", maps[i]);
        } else {
            keyValues(v[i], maps[i]);
        }
    }
    std::map<std::string, bool> keys;
    for (const auto& m : maps) {
        for (const auto& kv : m) keys[kv.first] = true;
    }
    std::vector<SaveField> out;
    for (const auto& k : keys) {
        std::vector<std::string> vals;
        std::string type;
        bool differ = false;
        for (const auto& m : maps) {
            const auto it = m.find(k.first);
            vals.push_back(it == m.end() ? "(absent)" : it->second.second);
            if (it != m.end()) type = it->second.first;
            if (vals.size() > 1 && vals.back() != vals[vals.size() - 2]) differ = true;
        }
        if (!differ) continue;
        SaveField f;
        f.file = file;
        f.location = k.first;
        f.type = type;
        f.endianness = "n/a";
        f.values = vals;
        if (type == "number" || type == "bool") {
            std::vector<double> d;
            bool is_float = false;
            for (const auto& x : vals) {
                const double n = x == "true" ? 1 : x == "false" || x == "(absent)" ? 0 : std::strtod(x.c_str(), nullptr);
                is_float = is_float || (type == "number" && x.find_first_of(".eE") != std::string::npos);
                d.push_back(n);
            }
            classify(f, d, is_float);
        } else {
            f.transitions = vals.size() - 1;
            for (size_t i = 1; i < vals.size(); ++i) f.changed += vals[i] != vals[i - 1];
            f.category = "value";
        }
        out.push_back(f);
    }
    return out;
}

SaveReport analyzeSaves(const std::string& dir, const std::vector<reflist::Entry>& defs) {
    SaveReport r;
    // Snapshots: subfolders; files right in the folder make one snapshot of their own.
    std::vector<std::string> files = listFiles(dir, true);
    std::map<std::string, std::vector<std::string>> by_snapshot;
    bool loose = false;
    for (const auto& f : files) {
        const size_t s = f.find('/');
        if (s == std::string::npos) {
            loose = true;
            continue;
        }
        by_snapshot[f.substr(0, s)].push_back(f.substr(s + 1));
    }
    if (loose) r.warnings.push_back("files directly in " + dir + " are ignored: put each snapshot in its own subfolder");
    for (const auto& s : by_snapshot) {
        Snapshot sn;
        sn.label = s.first;
        sn.dir = dir + "/" + s.first;
        std::string meta;
        if (readFile(sn.dir + "/snapshot.txt", meta, 1 << 16)) {
            size_t pos = 0;
            while (pos <= meta.size()) {
                size_t nl = meta.find('\n', pos);
                if (nl == std::string::npos) nl = meta.size();
                const std::string l = trim(meta.substr(pos, nl - pos));
                pos = nl + 1;
                if (l.compare(0, 6, "event:") == 0) sn.event = trim(l.substr(6));
            }
        }
        r.snapshots.push_back(sn);
    }
    if (r.snapshots.size() < 2) {
        r.warnings.push_back(std::to_string(r.snapshots.size()) + " snapshot(s): comparing needs at least two");
    }

    // Every file path, compared over the snapshots that hold it.
    std::map<std::string, bool> paths;
    for (const auto& s : by_snapshot) {
        for (const auto& f : s.second) {
            if (f != "snapshot.txt") paths[f] = true;
        }
    }
    bool any_idle = false;
    for (size_t i = 1; i < r.snapshots.size(); ++i) any_idle = any_idle || isIdle(r.snapshots[i].event);
    for (const auto& p : paths) {
        SaveFile sf;
        sf.path = p.first;
        std::vector<std::string> versions;
        std::vector<size_t> idx;   // snapshot index of each version
        for (size_t i = 0; i < r.snapshots.size(); ++i) {
            std::string b;
            if (readFile(r.snapshots[i].dir + "/" + p.first, b, 64u << 20)) {
                versions.push_back(b);
                idx.push_back(i);
            }
        }
        sf.snapshots = versions.size();
        std::string lim;
        sf.format = versions.empty() ? "empty" : detectFormat(versions.back(), lim);
        for (const auto& b : versions) {   // a format change between snapshots is a finding too
            std::string l2;
            const std::string f2 = detectFormat(b, l2);
            if (f2 != sf.format && lim.empty()) lim = "format differs between snapshots (" + f2 + " / " + sf.format + ")";
        }
        sf.limitation = lim;
        const bool readable = sf.format == "json" || sf.format == "text" || sf.format == "binary" || sf.format == "gvas" ||
                              sf.format == "nrbf";
        if (versions.size() >= 2 && readable) {
            bool same_size = true;
            for (const auto& b : versions) same_size = same_size && b.size() == versions[0].size();
            if (!same_size && sf.format != "json" && sf.format != "text") {
                sf.limitation += std::string(sf.limitation.empty() ? "" : "; ") +
                                 "sizes differ: offsets after the first insertion may have moved, only the common prefix "
                                 "was compared";
            }
            sf.fields = sf.format == "json" || sf.format == "text" ? diffKeyed(p.first, versions, sf.format == "json")
                                                                   : diffBinary(p.first, versions);
        } else if (versions.size() < 2 && sf.limitation.empty()) {
            sf.limitation = "only in one snapshot";
        }

        for (auto& f : sf.fields) {
            // Which transitions it changed in, and whether those are all event transitions (never idle ones).
            bool only_events = true, changed_any = false;
            for (size_t k = 1; k < f.values.size(); ++k) {
                if (f.values[k] == f.values[k - 1]) continue;
                changed_any = true;
                const Snapshot& s = r.snapshots[idx[k]];
                f.changed_in.push_back(s.label + (s.event.empty() ? "" : " (" + s.event + ")"));
                if (s.event.empty() || isIdle(s.event)) only_events = false;
            }
            f.event_specific = changed_any && only_events && any_idle;
            // Name correlation (keyed formats): the key reads like an achievement of the list.
            if (sf.format == "json" || sf.format == "text") {
                std::string leaf = f.location;
                const size_t dot = leaf.find_last_of('.');
                if (dot != std::string::npos) leaf = leaf.substr(dot + 1);
                int best = 0;
                for (const auto& d : defs) {
                    std::string how;
                    const int s = reflist::similarity(leaf, d, how);
                    if (s >= 64 && s > best) {
                        best = s;
                        f.correlation = "key \"" + leaf + "\" ~ " + (d.id.empty() ? d.name : d.id) + " (" + how + ")";
                        f.correlated = d.id.empty() ? d.name : d.id;
                    }
                }
            }
        }
        r.files.push_back(sf);
    }

    // Event correlation, once every file is compared: a field that changed only at a snapshot whose note names a known
    // achievement. How many fields changed only there is said too: one of many is weak evidence.
    std::map<std::string, size_t> only_there;
    for (const auto& sf : r.files) {
        for (const auto& f : sf.fields) {
            if (f.event_specific && !f.noise && f.changed_in.size() == 1) ++only_there[f.changed_in[0]];
        }
    }
    for (auto& sf : r.files) {
        for (auto& f : sf.fields) {
            if (f.event_specific && f.correlation.empty() && f.changed_in.size() == 1) {
                const std::string ev = normText(f.changed_in[0]);
                for (const auto& d : defs) {
                    const std::string k1 = normText(d.id), k2 = normText(d.name);
                    if ((!k1.empty() && (" " + ev + " ").find(" " + k1 + " ") != std::string::npos) ||
                        (!k2.empty() && ev.find(k2) != std::string::npos)) {
                        f.correlation = "changed only at " + f.changed_in[0] + ", whose note names " + (d.id.empty() ? d.name : d.id) +
                                        " (1 of " + std::to_string(only_there[f.changed_in[0]]) + " fields that changed only there)";
                        f.correlated = d.id.empty() ? d.name : d.id;
                        break;
                    }
                }
            }
            if (!f.noise && (f.category == "boolean_flag" || f.category == "bitfield" || f.category == "counter") &&
                (f.event_specific || !f.correlation.empty())) {
                ++r.promising;
            }
        }
        // Most useful first: name-correlated, event-specific, then other non-noise, then noise.
        std::stable_sort(sf.fields.begin(), sf.fields.end(), [](const SaveField& a, const SaveField& b) {
            const auto rank = [](const SaveField& f) {
                return f.noise ? 4 : f.correlation.compare(0, 4, "key ") == 0 ? 0 : (f.event_specific || !f.correlation.empty()) ? 1
                                                                                  : f.category == "value" ? 3 : 2;
            };
            return rank(a) < rank(b);
        });
        sf.fields_total = sf.fields.size();
        if (sf.fields.size() > kMaxFieldsPerFile) sf.fields.resize(kMaxFieldsPerFile);
    }
    return r;
}

json::Value saveJson(const SaveReport& r) {
    json::Value o = json::Value::object();
    json::Value snaps = json::Value::array();
    for (const auto& s : r.snapshots) {
        json::Value x = json::Value::object();
        x.set("label", jstr(s.label));
        x.set("path", jstr(s.dir));
        x.set("event", jstr(s.event));
        snaps.items.push_back(x);
    }
    o.set("snapshots", snaps);
    size_t fields = 0, noise = 0;
    json::Value files = json::Value::array();
    for (const auto& f : r.files) {
        json::Value x = json::Value::object();
        x.set("path", jstr(f.path));
        x.set("format", jstr(f.format));
        x.set("limitation", jstr(f.limitation));
        x.set("snapshots", jnum(static_cast<long long>(f.snapshots)));
        x.set("fields_total", jnum(static_cast<long long>(f.fields_total)));
        json::Value fl = json::Value::array();
        for (const auto& y : f.fields) {
            ++fields;
            noise += y.noise;
            json::Value z = json::Value::object();
            z.set("location", jstr(y.location));
            z.set("type", jstr(y.type));
            z.set("endianness", jstr(y.endianness));
            z.set("values", jstrs(y.values));
            z.set("changed", jnum(static_cast<long long>(y.changed)));
            z.set("transitions", jnum(static_cast<long long>(y.transitions)));
            z.set("consistent", jbool(y.transitions && y.changed == y.transitions));
            z.set("category", jstr(y.category));
            z.set("noise", jbool(y.noise));
            z.set("event_specific", jbool(y.event_specific));
            z.set("changed_in", jstrs(y.changed_in));
            z.set("context", jstr(y.context));
            z.set("correlation", jstr(y.correlation));
            z.set("basis", jstr("heuristic"));
            fl.items.push_back(z);
        }
        x.set("fields", fl);
        files.items.push_back(x);
    }
    o.set("files", files);
    o.set("warnings", jstrs(r.warnings));
    o.set("promising_fields", jnum(static_cast<long long>(r.promising)));
    o.set("summary", jstr(std::to_string(r.snapshots.size()) + " snapshot(s), " + std::to_string(r.files.size()) + " file(s), " +
                          std::to_string(fields) + " changing field(s) (" + std::to_string(noise) + " likely noise), " +
                          std::to_string(r.promising) + " promising"));
    return o;
}

} // namespace scout
