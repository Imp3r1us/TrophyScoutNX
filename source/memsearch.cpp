#include "memsearch.h"

#include "json.h"
#include "reflist.h"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace memsearch {

namespace {

constexpr size_t kChunk = 0x100000;   // game memory read per call

// Candidates file record: address u64, then the value's bytes (4, or 8 for f64), little endian like the console.
size_t valueBytes(Type t) { return typeSize(t) == 8 ? 8 : 4; }
size_t recordSize(Type t) { return 8 + valueBytes(t); }

std::string hexOf(u64 v) {
    char b[24];
    std::snprintf(b, sizeof(b), "%llX", static_cast<unsigned long long>(v));
    return b;
}

u64 load64(const u8* p) {
    u64 v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// Buffered record writer (big writes: the SD card is slow with small ones).
class Out {
public:
    explicit Out(const std::string& path) : fp_(std::fopen(path.c_str(), "wb")) { buf_.reserve(kBuf); }
    ~Out() {
        if (fp_) std::fclose(fp_);
    }
    bool ok() const { return fp_ && !failed_; }
    void bytes(const void* p, size_t n) {
        const u8* b = static_cast<const u8*>(p);
        if (n >= kBuf) {
            flush();
            failed_ |= std::fwrite(b, 1, n, fp_) != n;
            return;
        }
        if (buf_.size() + n > kBuf) flush();
        buf_.insert(buf_.end(), b, b + n);
    }
    void record(u64 addr, u64 value, size_t value_bytes) {
        u8 r[16];
        std::memcpy(r, &addr, 8);
        std::memcpy(r + 8, &value, value_bytes);   // little endian: the low bytes
        bytes(r, 8 + value_bytes);
    }
    bool close() {
        flush();
        const bool good = fp_ && !failed_ && std::fclose(fp_) == 0;
        fp_ = nullptr;
        return good;
    }

private:
    static constexpr size_t kBuf = 0x40000;
    void flush() {
        if (!fp_ || buf_.empty()) return;
        failed_ |= std::fwrite(buf_.data(), 1, buf_.size(), fp_) != buf_.size();
        buf_.clear();
    }
    FILE* fp_;
    bool failed_ = false;
    std::vector<u8> buf_;
};

std::string tooMany(Type t) {
    return std::string("more than 16 million matches: search again with a value that isn't 0 or 1") +
           (typeSize(t) < 4 ? ", or the u32 type" : "") + ", or main only (Scope)";
}

// An integer value's bytes, for a search by bytes; false when the type can't hold it (nothing will match).
bool encodeInt(Type t, double v, u64& raw) {
    if (v != std::floor(v)) return false;
    if (t == Type::S32) {
        if (v < -2147483648.0 || v > 2147483647.0) return false;
        raw = static_cast<u32>(static_cast<s32>(v));
        return true;
    }
    if (v < 0 || v > typeMax(t)) return false;
    raw = static_cast<u64>(v);
    return true;
}

u64 totalSize(const std::vector<Region>& rs) {
    u64 t = 0;
    for (const auto& r : rs) t += r.size;
    return t;
}

std::string matchKey(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') o += static_cast<char>(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) o += c;
    }
    return o;
}

std::string slug(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) o += c;
        else if (!o.empty() && o.back() != '_') o += '_';
    }
    while (!o.empty() && o.back() == '_') o.pop_back();
    return o.empty() ? "memory" : o;
}

bool readFile(const std::string& path, std::string& out) {
    out.clear();
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof(b), fp)) > 0;) out.append(b, n);
    std::fclose(fp);
    return true;
}

bool writeFile(const std::string& path, const std::string& data) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), fp) == data.size();
    return std::fclose(fp) == 0 && ok;
}

bool mkdirs(const std::string& path) {
    for (size_t at = 0; at != std::string::npos;) {
        at = path.find('/', at + 1);
        const std::string part = path.substr(0, at);
        if (part.empty() || part.back() == ':') continue;   // "sdmc:"
        mkdir(part.c_str(), 0777);
    }
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

} // namespace

const char* kindName(Kind k) {
    switch (k) {
        case Kind::Main: return "main";
        case Kind::Heap: return "heap";
        case Kind::Alias: return "alias";
        default: return "other";
    }
}

Kind Bases::kindOf(u64 a) const {
    if (a >= main && a - main < main_size) return Kind::Main;
    if (a >= heap && a - heap < heap_size) return Kind::Heap;
    if (a >= alias && a - alias < alias_size) return Kind::Alias;
    return Kind::Other;
}

std::string Bases::text(u64 a) const {
    switch (kindOf(a)) {
        case Kind::Main: return "main+" + hexOf(a - main);
        case Kind::Heap: return "heap+" + hexOf(a - heap);
        case Kind::Alias: return "alias+" + hexOf(a - alias);
        default: return "0x" + hexOf(a);
    }
}

int typeSize(Type t) {
    switch (t) {
        case Type::U8: return 1;
        case Type::U16: return 2;
        case Type::F64: return 8;
        default: return 4;
    }
}

const char* typeName(Type t) {
    switch (t) {
        case Type::U8: return "u8";
        case Type::U16: return "u16";
        case Type::U32: return "u32";
        case Type::S32: return "s32";
        case Type::F32: return "f32";
        case Type::F64: return "f64";
    }
    return "u32";
}

bool parseType(const std::string& s, Type& out) {
    for (Type t : kTypes) {
        if (s == typeName(t)) {
            out = t;
            return true;
        }
    }
    return false;
}

bool isFloat(Type t) { return t == Type::F32 || t == Type::F64; }
bool isSigned(Type t) { return t == Type::S32 || isFloat(t); }

double typeMax(Type t) {
    switch (t) {
        case Type::U8: return 255;
        case Type::U16: return 65535;
        case Type::U32: return 4294967295.0;
        case Type::S32: return 2147483647.0;
        default: return 999999999.999;
    }
}

u64 loadRaw(const u8* p, Type t) {
    u64 v = 0;
    for (int i = typeSize(t) - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

double asNumber(u64 raw, Type t) {
    switch (t) {
        case Type::S32: return static_cast<s32>(static_cast<u32>(raw));
        case Type::F32: {
            const u32 b = static_cast<u32>(raw);
            float f;
            std::memcpy(&f, &b, 4);
            return f;
        }
        case Type::F64: {
            double d;
            std::memcpy(&d, &raw, 8);
            return d;
        }
        default: return static_cast<double>(raw);
    }
}

std::string numberText(double v, Type t) {
    if (!std::isfinite(v)) return "0";
    char b[48];
    if (!isFloat(t)) std::snprintf(b, sizeof(b), "%.0f", std::round(v));
    else std::snprintf(b, sizeof(b), t == Type::F32 ? "%.7g" : "%.15g", v);
    return std::strcmp(b, "-0") == 0 ? "0" : b;
}

const char* opName(Op op) {
    switch (op) {
        case Op::Equal: return "equal to";
        case Op::NotEqual: return "not equal to";
        case Op::Less: return "below";
        case Op::Greater: return "above";
        case Op::Changed: return "changed";
        case Op::Unchanged: return "unchanged";
        case Op::Increased: return "increased";
        case Op::Decreased: return "decreased";
        case Op::IncreasedBy: return "increased by";
        case Op::DecreasedBy: return "decreased by";
        case Op::BitFlip: return "flag flipped";
    }
    return "?";
}

bool opTakesValue(Op op) {
    return op == Op::Equal || op == Op::NotEqual || op == Op::Less || op == Op::Greater || op == Op::IncreasedBy ||
           op == Op::DecreasedBy || op == Op::BitFlip;
}

bool keep(Op op, Type t, u64 old_raw, u64 cur_raw, double arg, double eps) {
    if (op == Op::BitFlip) {
        if (isFloat(t)) return false;
        return arg <= 0 ? old_raw == 0 && cur_raw != 0 : (old_raw ^ cur_raw) == static_cast<u64>(arg);
    }
    const double c = asNumber(cur_raw, t), o = asNumber(old_raw, t);
    if (!std::isfinite(c)) return false;
    const double e = isFloat(t) ? std::max(0.0, eps) : 0;
    const bool had = std::isfinite(o);
    switch (op) {
        case Op::Equal: return std::fabs(c - arg) <= e;
        case Op::NotEqual: return std::fabs(c - arg) > e;
        case Op::Less: return c < arg;
        case Op::Greater: return c > arg;
        case Op::Changed: return !had || std::fabs(c - o) > e;
        case Op::Unchanged: return had && std::fabs(c - o) <= e;
        case Op::Increased: return had && c > o + e;
        case Op::Decreased: return had && c < o - e;
        case Op::IncreasedBy: return had && c > o && std::fabs(c - o - arg) <= e;
        case Op::DecreasedBy: return had && c < o && std::fabs(o - c - arg) <= e;
        case Op::BitFlip: break;
    }
    return false;
}

std::string writeState(const State& s) {
    std::string o = "# TrophyScout memory search\n";
    auto line = [&](const char* k, const std::string& v) { o += std::string(k) + "=" + v + "\n"; };
    line("tid", s.tid);
    line("build", s.build);
    line("pid", std::to_string(s.pid));
    line("type", typeName(s.type));
    if (isFloat(s.type)) line("eps", numberText(s.eps, Type::F64));
    line("scope", std::to_string(s.scope));
    line("step", std::to_string(s.step));
    line("mode", s.snapshot ? "snapshot" : "list");
    line("count", std::to_string(s.count));
    line("main", hexOf(s.bases.main) + " " + hexOf(s.bases.main_size));
    line("heap", hexOf(s.bases.heap) + " " + hexOf(s.bases.heap_size));
    line("alias", hexOf(s.bases.alias) + " " + hexOf(s.bases.alias_size));
    for (const auto& r : s.regions) line("region", hexOf(r.base) + " " + hexOf(r.size) + " " + kindName(r.kind));
    for (const auto& h : s.history) line("step_done", h);
    return o;
}

bool parseState(const std::string& text, State& s) {
    s = State();
    bool any = false;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string l = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        const size_t eq = l.find('=');
        if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
        const std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        auto two = [&](u64& a, u64& b) {
            char* end = nullptr;
            a = std::strtoull(v.c_str(), &end, 16);
            b = std::strtoull(end, &end, 16);
            return end;
        };
        any = true;
        if (k == "tid") s.tid = v;
        else if (k == "build") s.build = v;
        else if (k == "pid") s.pid = std::strtoull(v.c_str(), nullptr, 10);
        else if (k == "type") parseType(v, s.type);
        else if (k == "width") s.type = v == "1" ? Type::U8 : v == "2" ? Type::U16 : Type::U32;   // saved before typed searches
        else if (k == "eps") s.eps = std::strtod(v.c_str(), nullptr);
        else if (k == "scope") s.scope = std::atoi(v.c_str());
        else if (k == "step") s.step = static_cast<u32>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "mode") s.snapshot = v == "snapshot";
        else if (k == "count") s.count = std::strtoull(v.c_str(), nullptr, 10);
        else if (k == "main") two(s.bases.main, s.bases.main_size);
        else if (k == "heap") two(s.bases.heap, s.bases.heap_size);
        else if (k == "alias") two(s.bases.alias, s.bases.alias_size);
        else if (k == "step_done") s.history.push_back(v);
        else if (k == "region") {
            Region r;
            const char* end = two(r.base, r.size);
            while (*end == ' ') ++end;
            const std::string kind = end;
            r.kind = kind == "main" ? Kind::Main : kind == "heap" ? Kind::Heap : kind == "alias" ? Kind::Alias : Kind::Other;
            s.regions.push_back(r);
        }
    }
    std::sort(s.regions.begin(), s.regions.end(), [](const Region& a, const Region& b) { return a.base < b.base; });
    return any && !s.tid.empty();
}

std::vector<Region> inScope(const std::vector<Region>& all, int scope) {
    std::vector<Region> o;
    for (const auto& r : all) {
        if ((r.kind == Kind::Main && (scope & 1)) || (r.kind == Kind::Heap && (scope & 2))) o.push_back(r);
    }
    std::sort(o.begin(), o.end(), [](const Region& a, const Region& b) { return a.base < b.base; });
    return o;
}

bool searchKnown(const std::vector<Region>& regions, const Reader& read, Type t, double value, double eps,
                 const std::string& out_path, u64& count, std::string& why, const Progress& progress) {
    count = 0;
    const int width = typeSize(t);
    const size_t vb = valueBytes(t);
    u64 want = 0;
    const bool ints = !isFloat(t), possible = ints ? encodeInt(t, value, want) : std::isfinite(value);
    Out out(out_path);
    if (!out.ok()) {
        why = "can't write " + out_path;
        return false;
    }
    std::vector<u8> buf(kChunk);
    const u64 total = totalSize(regions);
    u64 done = 0;
    for (const auto& r : regions) {
        for (u64 at = 0; at < r.size; at += kChunk) {
            const size_t n = static_cast<size_t>(std::min<u64>(kChunk, r.size - at));
            if (progress) progress(total ? static_cast<double>(done + at) / total : 0);
            if (!possible || !read(r.base + at, buf.data(), n)) continue;
            for (size_t o = 0; o + width <= n; o += width) {
                const u64 raw = loadRaw(&buf[o], t);
                if (ints ? raw != want : !keep(Op::Equal, t, raw, raw, value, eps)) continue;
                if (++count > kMaxCandidates) {
                    why = tooMany(t);
                    out.close();
                    std::remove(out_path.c_str());
                    return false;
                }
                out.record(r.base + at + o, raw, vb);
            }
        }
        done += r.size;
    }
    if (!out.close()) {
        why = "can't write " + out_path + " (SD card full?)";
        return false;
    }
    return true;
}

bool snapshot(const std::vector<Region>& regions, const Reader& read, Type t, const std::string& out_path, u64& count,
              std::string& why, const Progress& progress) {
    count = 0;
    const int width = typeSize(t);
    const u64 total = totalSize(regions);
    if (total > kMaxSnapshot) {
        why = "the memory to copy is " + std::to_string(total >> 20) + " MB, too much for one file: choose Scope main";
        return false;
    }
    Out out(out_path);
    if (!out.ok()) {
        why = "can't write " + out_path;
        return false;
    }
    std::vector<u8> buf(kChunk);
    u64 done = 0;
    for (const auto& r : regions) {
        for (u64 at = 0; at < r.size; at += kChunk) {
            const size_t n = static_cast<size_t>(std::min<u64>(kChunk, r.size - at));
            if (progress) progress(total ? static_cast<double>(done + at) / total : 0);
            if (!read(r.base + at, buf.data(), n)) std::fill_n(buf.begin(), n, 0);   // compared, and dropped, as 0
            out.bytes(buf.data(), n);
        }
        done += r.size;
        count += r.size / width;
    }
    if (!out.close()) {
        why = "can't write " + out_path + " (SD card full?)";
        return false;
    }
    return true;
}

bool refine(const State& s, const std::string& in_path, const Reader& read, Op op, double arg, const std::string& out_path,
            u64& count, std::string& why, const Progress& progress) {
    count = 0;
    const Type t = s.type;
    const int width = typeSize(t);
    const size_t vb = valueBytes(t), rec = recordSize(t);
    FILE* in = std::fopen(in_path.c_str(), "rb");
    if (!in) {
        why = "can't read " + in_path + ": start a new search";
        return false;
    }
    Out out(out_path);
    if (!out.ok()) {
        std::fclose(in);
        why = "can't write " + out_path;
        return false;
    }
    bool ok = true;
    if (s.snapshot) {
        std::vector<u8> cur(kChunk), old(kChunk);
        const u64 total = totalSize(s.regions);
        u64 done = 0;
        for (const auto& r : s.regions) {
            for (u64 at = 0; at < r.size && ok; at += kChunk) {
                const size_t n = static_cast<size_t>(std::min<u64>(kChunk, r.size - at));
                if (progress) progress(total ? static_cast<double>(done + at) / total : 0);
                if (std::fread(old.data(), 1, n, in) != n) {
                    why = in_path + " is shorter than its regions: start a new search";
                    ok = false;
                    break;
                }
                if (!read(r.base + at, cur.data(), n)) continue;
                for (size_t o = 0; o + width <= n; o += width) {
                    const u64 c = loadRaw(&cur[o], t);
                    if (!keep(op, t, loadRaw(&old[o], t), c, arg, s.eps)) continue;
                    if (++count > kMaxCandidates) {
                        why = tooMany(t) + " (or increased / decreased first)";
                        ok = false;
                        break;
                    }
                    out.record(r.base + at + o, c, vb);
                }
            }
            if (!ok) break;
            done += r.size;
        }
    } else {
        constexpr size_t kWindow = 0x10000;
        std::vector<u8> recs(rec * 0x4000), win(kWindow);
        u64 wbase = 0, wlen = 0, bad_lo = 1, bad_hi = 0, seen = 0;
        for (size_t got; (got = std::fread(recs.data(), rec, 0x4000, in)) > 0;) {
            if (progress) progress(s.count ? static_cast<double>(seen) / s.count : 0);
            seen += got;
            for (size_t i = 0; i < got; ++i) {
                u64 a, old = 0;
                std::memcpy(&a, &recs[i * rec], 8);
                std::memcpy(&old, &recs[i * rec + 8], vb);
                if (a >= bad_lo && a < bad_hi) continue;
                if (a < wbase || a + width > wbase + wlen) {
                    // The region holding it: the window doesn't cross its end.
                    auto it = std::upper_bound(s.regions.begin(), s.regions.end(), a,
                                               [](u64 v, const Region& r) { return v < r.base; });
                    if (it == s.regions.begin()) continue;
                    --it;
                    if (a + width > it->base + it->size) continue;
                    wbase = a;
                    wlen = std::min<u64>(kWindow, it->base + it->size - a);
                    if (!read(wbase, win.data(), static_cast<size_t>(wlen))) {
                        bad_lo = wbase;
                        bad_hi = wbase + wlen;
                        wlen = 0;
                        continue;
                    }
                }
                const u64 c = loadRaw(&win[static_cast<size_t>(a - wbase)], t);
                if (!keep(op, t, old, c, arg, s.eps)) continue;
                ++count;
                out.record(a, c, vb);
            }
        }
    }
    std::fclose(in);
    if (!out.close() && ok) {
        why = "can't write " + out_path + " (SD card full?)";
        ok = false;
    }
    if (!ok) std::remove(out_path.c_str());
    return ok;
}

std::vector<Cand> readCands(const std::string& path, Type t, u64 first, size_t n) {
    std::vector<Cand> o;
    const size_t rec = recordSize(t), vb = valueBytes(t);
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return o;
    if (std::fseek(fp, static_cast<long>(first * rec), SEEK_SET) == 0) {
        std::vector<u8> recs(rec * n);
        const size_t got = std::fread(recs.data(), rec, n, fp);
        for (size_t i = 0; i < got; ++i) {
            Cand c;
            std::memcpy(&c.addr, &recs[i * rec], 8);
            std::memcpy(&c.value, &recs[i * rec + 8], vb);
            o.push_back(c);
        }
    }
    std::fclose(fp);
    return o;
}

bool readValue(const Reader& read, u64 addr, Type t, u64& raw) {
    u8 b[8] = {};
    if (!read(addr, b, static_cast<size_t>(typeSize(t)))) return false;
    raw = loadRaw(b, t);
    return true;
}

// ---- Pointer paths

std::string Chain::text() const {
    if (offsets.empty()) return "";
    std::string o(offsets.size() - 1, '[');
    o += "main+" + hexOf(static_cast<u64>(offsets[0]));
    for (size_t i = 1; i < offsets.size(); ++i) o += "]+" + hexOf(static_cast<u64>(offsets[i]));
    return o;
}

bool parseChain(const std::string& text, Chain& out) {
    out = Chain();
    size_t p = 0, open = 0;
    while (p < text.size() && text[p] == '[') ++open, ++p;
    if (text.compare(p, 5, "main+") != 0) return false;
    p += 5;
    auto hex = [&](s64& v) {
        const size_t start = p;
        u64 x = 0;
        while (p < text.size() && std::isxdigit(static_cast<unsigned char>(text[p]))) {
            const char c = text[p++];
            x = x * 16 + static_cast<u64>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        }
        v = static_cast<s64>(x);
        return p > start;
    };
    s64 v = 0;
    if (!hex(v)) return false;
    out.offsets.push_back(v);
    for (size_t i = 0; i < open; ++i) {
        if (p >= text.size() || text[p] != ']') return false;
        ++p;
        v = 0;
        if (p < text.size() && text[p] == '+') {
            ++p;
            if (!hex(v)) return false;
        }
        out.offsets.push_back(v);
    }
    return p == text.size();
}

bool resolve(const Chain& c, const Bases& b, const Reader& read, u64& out) {
    if (c.offsets.empty()) return false;
    u64 a = b.main + static_cast<u64>(c.offsets[0]);
    for (size_t i = 1; i < c.offsets.size(); ++i) {
        u8 p[8];
        if (!read(a, p, 8)) return false;
        const u64 ptr = load64(p);
        if (!ptr) return false;
        a = ptr + static_cast<u64>(c.offsets[i]);
    }
    out = a;
    return true;
}

std::vector<Chain> pointerSearch(const std::vector<Region>& regions, const Bases& b, const Reader& read, u64 target,
                                 const PointerOptions& opt, bool& capped, const Progress& progress) {
    capped = false;
    struct Node {
        u64 addr;
        s64 off;      // what to add to the pointer read here... at the parent: addr(child) - value
        s32 parent;   // index in the previous level, -1 for the target
    };
    struct Found {
        size_t level;
        Chain c;
        u64 cost;
    };
    std::vector<std::vector<Node>> levels(1, std::vector<Node>{{target, 0, -1}});
    std::vector<Found> found;
    const int depth = std::max(1, std::min(4, opt.depth));
    std::vector<Region> mains, heaps;
    for (const auto& r : regions) {   // other modules, stacks, alias: no TrophyNX address for them
        if (r.kind == Kind::Main) mains.push_back(r);
        else if (r.kind == Kind::Heap) heaps.push_back(r);
    }
    u64 work = 0, done = 0;
    for (int l = 1; l <= depth; ++l) work += totalSize(mains) + (l < depth ? totalSize(heaps) : 0);
    std::vector<u8> buf(kChunk);

    for (int l = 1; l <= depth; ++l) {
        std::vector<Node>& prev = levels.back();
        if (prev.empty()) break;
        std::sort(prev.begin(), prev.end(), [](const Node& x, const Node& y) { return x.addr < y.addr; });
        std::vector<Node> next;
        const u64 lo = prev.front().addr > opt.max_offset ? prev.front().addr - opt.max_offset : 0;
        const u64 hi = prev.back().addr;
        auto scan = [&](const Region& r, bool in_main) {
            for (u64 at = 0; at < r.size; at += kChunk) {
                const size_t n = static_cast<size_t>(std::min<u64>(kChunk, r.size - at));
                if (progress) progress(work ? static_cast<double>(done + at) / work : 0);
                if (!read(r.base + at, buf.data(), n)) continue;
                for (size_t o = 0; o + 8 <= n; o += 8) {
                    const u64 v = load64(&buf[o]);
                    if (v < lo || v > hi) continue;
                    // Nodes at v .. v + max_offset.
                    auto it = std::lower_bound(prev.begin(), prev.end(), v, [](const Node& x, u64 a) { return x.addr < a; });
                    const u64 p = r.base + at + o;
                    for (int k = 0; it != prev.end() && it->addr - v <= opt.max_offset && k < 4; ++it, ++k) {
                        const s32 idx = static_cast<s32>(it - prev.begin());
                        if (in_main) {
                            Found f;
                            f.level = static_cast<size_t>(l);
                            f.c.offsets.push_back(static_cast<s64>(p - b.main));
                            f.c.offsets.push_back(static_cast<s64>(it->addr - v));
                            f.cost = it->addr - v;
                            for (s32 q = idx, lv = l - 1; levels[static_cast<size_t>(lv)][static_cast<size_t>(q)].parent >= 0; --lv) {
                                const Node& nd = levels[static_cast<size_t>(lv)][static_cast<size_t>(q)];
                                f.c.offsets.push_back(nd.off);
                                f.cost += static_cast<u64>(nd.off);
                                q = nd.parent;
                            }
                            if (found.size() < opt.max_results * 4) found.push_back(f);
                        } else if (next.size() < opt.max_nodes) {
                            next.push_back(Node{p, static_cast<s64>(it->addr - v), idx});
                        } else {
                            capped = true;
                        }
                    }
                }
            }
            done += r.size;
        };
        for (const auto& r : mains) scan(r, true);
        if (l < depth) {
            for (const auto& r : heaps) scan(r, false);
        }
        levels.push_back(std::move(next));
    }
    std::stable_sort(found.begin(), found.end(), [](const Found& x, const Found& y) {
        return x.level != y.level ? x.level < y.level : x.cost < y.cost;
    });
    std::vector<Chain> out;
    for (const auto& f : found) {
        if (out.size() >= opt.max_results) break;
        out.push_back(f.c);
    }
    if (progress) progress(1);
    return out;
}

// ---- TrophyNX rules

std::vector<Achievement> achievementsFor(const std::string& tnx_json, const std::string& reflist_text) {
    std::vector<Achievement> out;
    json::Value root;
    std::string why;
    if (!tnx_json.empty() && json::parse(tnx_json, root, why) && root.isObject()) {
        if (const json::Value* achs = root.get("achievements")) {
            for (const auto& e : achs->items) {
                if (!e.isObject()) continue;
                Achievement a;
                a.id = e.text("id");
                a.name = e.text("name");
                a.desc = e.text("desc");
                const json::Value* h = e.get("hidden");
                a.hidden = h && h->type == json::Value::Bool && h->b;
                a.from = "TrophyNX list";
                if (!a.id.empty() || !a.name.empty()) out.push_back(a);
            }
        }
    }
    reflist::List list;
    if (!reflist_text.empty() && reflist::parse(reflist_text, list, why)) {
        const size_t own = out.size();
        for (const auto& r : list.entries) {
            bool have = false;
            for (size_t i = 0; i < own && !have; ++i) {
                have = (!r.id.empty() && (matchKey(out[i].id) == matchKey(r.id) || out[i].id == slug(r.id))) ||
                       (!matchKey(r.name).empty() && matchKey(out[i].name) == matchKey(r.name));
            }
            if (have) continue;
            Achievement a;
            a.id = r.id;
            a.name = r.name;
            a.desc = r.desc;
            a.hidden = r.hidden;
            a.from = list.source.empty() ? "reference list" : list.source;
            out.push_back(a);
        }
    }
    return out;
}

u32 targetFromText(const std::string& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) continue;
        u64 v = 0;
        size_t j = i;
        while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j]))) v = std::min<u64>(v * 10 + (text[j++] - '0'), 0xFFFFFFFFull);
        // Thousands separators: "1,000", "10.000", "1 000" (exactly three digits after each).
        while (j + 3 < text.size() && (text[j] == ',' || text[j] == '.' || text[j] == ' ') &&
               std::isdigit(static_cast<unsigned char>(text[j + 1])) && std::isdigit(static_cast<unsigned char>(text[j + 2])) &&
               std::isdigit(static_cast<unsigned char>(text[j + 3])) &&
               (j + 4 >= text.size() || !std::isdigit(static_cast<unsigned char>(text[j + 4])))) {
            v = std::min<u64>(v * 1000 + (text[j + 1] - '0') * 100 + (text[j + 2] - '0') * 10 + (text[j + 3] - '0'), 0xFFFFFFFFull);
            j += 4;
        }
        return v ? static_cast<u32>(v) : 1;
    }
    return 1;
}

namespace {

std::string maskText(double m) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llX", static_cast<unsigned long long>(m));
    return b;
}

json::Value ruleJson(const RuleSpec& r) {
    json::Value rule = json::Value::object();
    rule.set("type", json::Value::str("memory"));
    rule.set("value_type", json::Value::str(typeName(r.type)));
    rule.set("cmp", json::Value::str(r.cmp));
    if (r.cmp == "&") rule.set("target", json::Value::str(maskText(r.target)));   // "0x4", as the unlock hook writes
    else rule.set("target", json::Value::num(numberText(r.target, r.type)));
    if (!r.change.empty()) rule.set("change", json::Value::str(r.change));
    if (r.max > 0) rule.set("max", json::Value::num(numberText(r.max, r.type)));
    json::Value builds = json::Value::object();
    builds.set(r.build, json::Value::str(r.address));
    rule.set("builds", builds);
    return rule;
}

bool sameRule(const json::Value& a, const json::Value& b) {
    for (const char* k : {"type", "value_type", "cmp", "change"}) {
        if (a.text(k) != b.text(k)) return false;
    }
    const json::Value* ta = a.get("target");
    const json::Value* tb = b.get("target");
    return ta && tb && ta->s == tb->s;
}

} // namespace

bool checkRule(const RuleSpec& r, std::string& why) {
    if (r.build.empty() || r.address.empty()) {
        why = "no build id or address for the rule";
        return false;
    }
    if (std::find(std::begin(kCmps), std::end(kCmps), r.cmp) == std::end(kCmps)) {
        why = "the comparison must be >=, >, <=, <, ==, != or &";
        return false;
    }
    if (std::find(std::begin(kChanges), std::end(kChanges), r.change) == std::end(kChanges)) {
        why = "the change must be none, becomes or increase";
        return false;
    }
    if (!std::isfinite(r.target) || !std::isfinite(r.max) || r.max < 0) {
        why = "the target or the max isn't a number";
        return false;
    }
    if (isFloat(r.type) && (r.cmp == "==" || r.cmp == "!=" || r.cmp == "&")) {
        why = std::string("a ") + typeName(r.type) + " value takes >=, >, <= or <: TrophyNX compares floats exactly";
        return false;
    }
    if (r.cmp == "&" && (r.target < 1 || r.target != std::floor(r.target) || r.target > typeMax(r.type))) {
        why = "a bit test (&) needs a mask of 1 or more that fits the type";
        return false;
    }
    if (r.cmp == "&" && r.change == "increase") {
        why = "a bit test can't count an increase";
        return false;
    }
    return true;
}

double suggestedMax(Type t, const std::string& cmp, double target, bool may_move) {
    if (!may_move || cmp == "&" || typeSize(t) < 4) return 0;
    const double m = std::max(9999999.0, std::fabs(target) * 10);
    return std::min(m, typeMax(t));
}

std::string describe(const RuleSpec& r) {
    std::string o = std::string(typeName(r.type)) + " at " + r.address + " " + r.cmp + " " +
                    (r.cmp == "&" ? maskText(r.target) : numberText(r.target, r.type));
    if (r.change == "becomes") o += ", becomes";
    else if (r.change == "increase") o += ", rise this session";
    if (r.max > 0) o += ", max " + numberText(r.max, r.type);
    return o;
}

bool addRule(const std::string& existing, const std::string& tid, const std::string& game, const Achievement& a,
             const RuleSpec& r, std::string& out, std::string& what, std::string& why) {
    if (!checkRule(r, why)) return false;
    json::Value root;
    if (existing.find_first_not_of(" \t\r\n") == std::string::npos) {
        root = json::Value::object();
        root.set("title_id", json::Value::str(tid));
        root.set("name", json::Value::str(game));
    } else if (!json::parse(existing, root, why) || !root.isObject()) {
        why = "the TrophyNX list isn't valid JSON (" + (why.empty() ? std::string("not an object") : why) + "): left as it is";
        return false;
    }
    json::Value* achs = root.get("achievements");
    if (!achs) achs = &root.set("achievements", json::Value::array());
    if (!achs->isArray()) {
        why = "the TrophyNX list's \"achievements\" isn't a list: left as it is";
        return false;
    }
    const std::string id = a.id.empty() ? slug(a.name) : a.id;
    json::Value* same = nullptr;
    for (auto& e : achs->items) {
        if (!e.isObject()) continue;
        if ((!a.id.empty() && (e.text("id") == a.id || e.text("id") == slug(a.id))) ||
            (!matchKey(a.name).empty() && matchKey(e.text("name")) == matchKey(a.name))) {
            same = &e;
            break;
        }
    }
    json::Value rule = ruleJson(r);
    const std::string label = a.name.empty() ? id : a.name;
    if (!same) {
        std::string nid = slug(id);
        for (int n = 2;; ++n) {
            bool taken = false;
            for (const auto& e : achs->items) taken |= e.text("id") == nid;
            if (!taken) break;
            nid = slug(id) + "_" + std::to_string(n);
        }
        json::Value e = json::Value::object();
        e.set("id", json::Value::str(nid));
        e.set("name", json::Value::str(a.name.empty() ? nid : a.name));
        e.set("desc", json::Value::str(a.desc));
        e.set("points", json::Value::num("10"));
        if (a.hidden) e.set("hidden", json::Value::boolean(true));
        e.set("rule", rule);
        e.set("_source", json::Value::str(kMemsearchSource));
        achs->items.push_back(e);
        what = "Added \"" + label + "\" to TrophyNX's list with the rule.";
    } else {
        json::Value* old = same->get("rule");
        const bool ours = same->text("_source") == kMemsearchSource || same->get("_memsearch");
        if (old && old->isObject() && ours && sameRule(*old, rule)) {
            // The same rule for another game version: one more build.
            json::Value* builds = old->get("builds");
            if (!builds || !builds->isObject()) builds = &old->set("builds", json::Value::object());
            const bool had = builds->get(r.build) != nullptr;
            builds->set(r.build, json::Value::str(r.address));
            if (r.max > 0) old->set("max", json::Value::num(numberText(r.max, r.type)));
            what = std::string(had ? "Replaced" : "Added") + " build " + r.build + "'s address in \"" + label + "\"'s rule.";
        } else {
            std::string kept;
            if (old && old->isObject() && !ours) {
                const bool hook = same->text("_source") == "trophyscout-hook" || same->get("_hook_filled");
                if (hook) {   // the unlock hook's: uninstalling it then takes "_hook_rule" out, not this rule
                    if (!same->get("_hook_rule")) same->set("_hook_rule", *old);
                    same->erase("_hook_filled");
                    kept = " (the unlock hook's rule is kept as _hook_rule)";
                } else {
                    same->set("_rule_before_memsearch", *old);
                    kept = " (its rule before is kept as _rule_before_memsearch)";
                }
            }
            same->set("rule", rule);
            if (same->text("_source") == "trophyscout-hook") same->set("_source", json::Value::str(kMemsearchSource));
            what = "Set \"" + label + "\"'s rule" + kept + ".";
        }
        if (same->text("_source") != kMemsearchSource) {
            same->set("_memsearch", json::Value::str("rule found by TrophyScout's memory search"));
        }
    }
    out = json::write(root);
    return true;
}

bool writeRule(const std::string& root, const std::string& tid, const std::string& game, const Achievement& a,
               const RuleSpec& r, std::string& what, std::string& why) {
    const std::string dir = root + "/switch/TrophyNX/games";
    const std::string list = dir + "/" + tid + ".json";
    std::string existing, merged;
    const bool had = readFile(list, existing);
    if (!addRule(existing, tid, game, a, r, merged, what, why)) return false;
    if (!mkdirs(dir)) {
        why = "can't make " + dir;
        return false;
    }
    if (had && !writeFile(list + ".bak", existing)) {
        why = "can't keep a copy of the list as " + list + ".bak";
        return false;
    }
    if (!writeFile(list, merged)) {
        why = "can't write " + list;
        return false;
    }
    what += had ? " The list as it was: " + tid + ".json.bak." : " New list " + list + ".";
    return true;
}

} // namespace memsearch
