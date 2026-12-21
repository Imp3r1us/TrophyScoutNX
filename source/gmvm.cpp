#include "gmvm.h"

#include "analyzer.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>

namespace gmvm {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return s;
}
bool has(const std::string& s, const char* n) { return s.find(n) != std::string::npos; }

// The chunks a script search needs, each read whole; pointers inside are absolute file offsets.
struct Form {
    struct Chunk {
        u64 base = 0;   // offset of the chunk's data (after its 8-byte header)
        std::vector<u8> data;
    };
    std::map<std::string, Chunk> chunks;

    const Chunk* at(u64 abs, u64 n) const {
        for (const auto& c : chunks) {
            if (abs >= c.second.base && abs + n <= c.second.base + c.second.data.size()) return &c.second;
        }
        return nullptr;
    }
    bool u32At(u64 abs, u32& v) const {
        const Chunk* c = at(abs, 4);
        if (!c) return false;
        std::memcpy(&v, &c->data[abs - c->base], 4);
        return true;
    }
    std::string str(u64 abs) const {   // a string pointer: points at the characters, NUL-terminated
        const Chunk* c = at(abs, 1);
        if (!c) return std::string();
        const u8* p = &c->data[abs - c->base];
        const size_t room = c->data.size() - (abs - c->base);
        const size_t n = strnlen(reinterpret_cast<const char*>(p), std::min<size_t>(room, 4096));
        return std::string(reinterpret_cast<const char*>(p), n);
    }
    std::vector<u32> list(const std::string& name) const {   // u32 count, then count absolute pointers
        std::vector<u32> out;
        auto it = chunks.find(name);
        if (it == chunks.end() || it->second.data.size() < 4) return out;
        const auto& d = it->second.data;
        u32 n;
        std::memcpy(&n, d.data(), 4);
        for (u32 i = 0; i < n && 4 + (i + 1) * 4ull <= d.size(); ++i) {
            u32 p;
            std::memcpy(&p, &d[4 + i * 4], 4);
            out.push_back(p);
        }
        return out;
    }
};

// Instruction size in bytes (bytecode 15-17), from its first word.
u32 instrSize(u32 w) {
    const u32 op = w >> 24, t1 = (w >> 16) & 0xF;
    switch (op) {
    case 0xC0: case 0xC1: case 0xC2: case 0xC3:   // push, pushloc, pushglb, pushbltn
        if (t1 == 0 || t1 == 3) return 12;          // double, int64
        if (t1 == 0xF) return 4;                    // int16: in the word
        return 8;                                   // float, int32, bool, variable, string
    case 0x45: return t1 == 0xF ? 4 : 8;           // pop (pop.e.v swap form has no operand)
    case 0xD9: return 8;                           // call
    case 0xFF: return t1 == 2 ? 8 : 4;             // break (2.3 extended forms carry an int32)
    default: return 4;
    }
}

} // namespace

bool unlockScriptName(const std::string& l) {
    static const char* const verbs[] = {"trigger", "unlock", "award", "grant", "give", "earn", "set_", "post", "complete"};
    static const char* const not_words[] = {"save", "load", "reset", "clear", "show", "check", "get_", "init", "draw",
                                            "display", "sync", "progress", "stat"};
    if (!analyzer::achievementWord(l)) return false;
    bool verb = false;
    for (const char* v : verbs) verb = verb || has(l, v);
    for (const char* n : not_words) {
        if (has(l, n)) return false;
    }
    return verb;
}

Script findUnlockScript(u64 size, const std::function<bool(u64, void*, size_t)>& read) {
    Script out;
    u8 h[8];
    if (size < 16 || !read(0, h, 8) || std::memcmp(h, "FORM", 4) != 0) {
        out.why = "not a GameMaker FORM file";
        return out;
    }
    Form f;
    static const char* const wanted[] = {"GEN8", "SCPT", "CODE", "FUNC", "STRG"};
    for (u64 off = 8; off + 8 <= size;) {
        u8 ch[8];
        if (!read(off, ch, 8)) break;
        u32 n;
        std::memcpy(&n, ch + 4, 4);
        const std::string name(reinterpret_cast<const char*>(ch), 4);
        if (off + 8 + n > size) break;
        if (std::find_if(std::begin(wanted), std::end(wanted), [&](const char* w) { return name == w; }) != std::end(wanted)) {
            if (n > 256u * 1024 * 1024) {
                out.why = name + " chunk too large";
                return out;
            }
            Form::Chunk c;
            c.base = off + 8;
            c.data.resize(n);
            if (n && !read(off + 8, c.data.data(), n)) {
                out.why = "can't read " + name;
                return out;
            }
            f.chunks[name] = std::move(c);
        }
        off += 8 + n;
    }
    for (const char* w : wanted) {
        if (!f.chunks.count(w)) {
            out.why = std::string("no ") + w + " chunk";
            return out;
        }
    }
    const auto& gen8 = f.chunks["GEN8"].data;
    out.bytecode = gen8.size() > 1 ? gen8[1] : 0;
    if (out.bytecode < 15 || out.bytecode > 17) {
        out.why = "bytecode version " + std::to_string(out.bytecode) + " (only 15-17 are read)";
        return out;
    }

    // Scripts named like an unlock (SCPT order is the runner's script numbering).
    std::vector<std::pair<int, std::string>> candidates;
    const std::vector<u32> scpt = f.list("SCPT");
    for (size_t i = 0; i < scpt.size(); ++i) {
        u32 np = 0;
        if (!f.u32At(scpt[i], np)) continue;
        const std::string name = f.str(np);
        if (name.empty() || !analyzer::achievementWord(lower(name))) continue;
        if (!unlockScriptName(lower(name))) {
            out.log.push_back("left out script " + name);
            continue;
        }
        candidates.emplace_back(static_cast<int>(i), name);
    }
    if (candidates.empty()) {
        out.why = "no script named like an unlock (trophy_unlock, unlock_achievement...)";
        return out;
    }

    // Each candidate's call sites, from FUNC: {name, occurrences, first call address}; each call's operand holds
    // the offset to the next one (low 27 bits).
    std::unordered_map<u32, size_t> call_of;   // call instruction address -> candidate
    const Form::Chunk& fc = f.chunks["FUNC"];
    u32 nf = 0;
    if (fc.data.size() >= 4) std::memcpy(&nf, fc.data.data(), 4);
    for (u32 i = 0; i < nf && 4 + (i + 1) * 12ull <= fc.data.size(); ++i) {
        u32 e[3];
        std::memcpy(e, &fc.data[4 + i * 12], 12);
        const std::string name = f.str(e[0]);
        for (size_t c = 0; c < candidates.size(); ++c) {
            if (candidates[c].second != name) continue;
            u32 a = e[2];
            for (u32 k = 0; k < e[1] && k < 100000; ++k) {
                u32 next;
                if (!f.u32At(a + 4, next)) break;
                call_of[a] = c;
                a += next & 0x07FFFFFF;
            }
        }
    }

    // Walk every code blob once: the string pushed last before a call (its first argument).
    const std::vector<u32> strg = f.list("STRG");
    std::vector<std::vector<std::string>> ids(candidates.size());
    std::vector<size_t> calls(candidates.size());
    std::vector<std::pair<u32, u32>> blobs;   // [start, end)
    for (u32 p : f.list("CODE")) {
        u32 len = 0, rel = 0, sub = 0;
        if (!f.u32At(p + 4, len) || !f.u32At(p + 12, rel) || !f.u32At(p + 16, sub)) continue;
        if (sub != 0) continue;   // a child entry inside its parent's bytecode
        const u32 start = p + 12 + rel;
        if (f.at(start, len)) blobs.emplace_back(start, start + len);
    }
    std::sort(blobs.begin(), blobs.end());
    blobs.erase(std::unique(blobs.begin(), blobs.end()), blobs.end());
    for (const auto& b : blobs) {
        s64 last_string = -1;   // STRG index pushed by the previous non-conv instruction
        for (u32 a = b.first; a + 4 <= b.second;) {
            u32 w = 0;
            if (!f.u32At(a, w)) break;
            const u32 op = w >> 24;
            auto it = call_of.find(a);
            if (op == 0xD9 && it != call_of.end() && (w & 0xFFFF) >= 1 && last_string >= 0 &&
                static_cast<size_t>(last_string) < strg.size()) {
                const std::string s = f.str(strg[static_cast<size_t>(last_string)] + 4);
                auto& v = ids[it->second];
                ++calls[it->second];
                if (!s.empty() && s.size() < 256 && std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
            }
            if (op == 0xC0 && ((w >> 16) & 0xF) == 6) {
                u32 si = 0;
                last_string = f.u32At(a + 4, si) ? static_cast<s64>(si) : -1;
            } else if (op != 0x07) {   // conv keeps the value
                last_string = -1;
            }
            a += instrSize(w);
        }
    }
    size_t best = 0;
    for (size_t c = 0; c < candidates.size(); ++c) {
        out.log.push_back("script " + candidates[c].second + " (number " + std::to_string(candidates[c].first) + "): " +
                          std::to_string(calls[c]) + " call(s) with a string, " + std::to_string(ids[c].size()) + " id(s)");
        if (ids[c].size() > ids[best].size()) best = c;
    }
    if (ids[best].empty()) {
        out.why = "no call to " + candidates[best].second + " passes a string";
        return out;
    }
    out.name = candidates[best].second;
    out.index = candidates[best].first;
    out.calls = calls[best];
    out.ids = ids[best];

    // The ids' own order: the blob that pushes every id (a table such as trophy_init's), with the number pushed
    // just before each one when there is one (a decimal string or an int).
    std::vector<u32> blob_entry;   // the CODE entry of each blob, for its name
    for (u32 p : f.list("CODE")) {
        u32 len = 0, rel = 0, sub = 0;
        if (!f.u32At(p + 4, len) || !f.u32At(p + 12, rel) || !f.u32At(p + 16, sub) || sub != 0) continue;
        const u32 start = p + 12 + rel;
        const auto at = std::lower_bound(blobs.begin(), blobs.end(), std::make_pair(start, start + len));
        if (at != blobs.end() && at->first == start) {
            if (blob_entry.size() < blobs.size()) blob_entry.resize(blobs.size(), 0);
            if (!blob_entry[static_cast<size_t>(at - blobs.begin())]) blob_entry[static_cast<size_t>(at - blobs.begin())] = p;
        }
    }
    for (size_t bi = 0; bi < blobs.size(); ++bi) {
        std::vector<std::string> order;
        std::vector<int> numbers;
        long long last_number = -1;   // pushed by the previous instruction
        for (u32 a = blobs[bi].first; a + 4 <= blobs[bi].second;) {
            u32 w = 0;
            if (!f.u32At(a, w)) break;
            const u32 op = w >> 24, t1 = (w >> 16) & 0xF;
            long long number = -1;
            if ((op & 0xFC) == 0xC0 && t1 == 6) {
                u32 si = 0;
                if (f.u32At(a + 4, si) && si < strg.size()) {
                    const std::string str = f.str(strg[si] + 4);
                    if (!str.empty() && str.size() < 6 && str.find_first_not_of("0123456789") == std::string::npos) {
                        number = std::atoll(str.c_str());
                    } else if (std::find(out.ids.begin(), out.ids.end(), str) != out.ids.end()) {
                        const auto had = std::find(order.begin(), order.end(), str);
                        if (had == order.end()) {
                            order.push_back(str);
                            numbers.push_back(static_cast<int>(last_number));
                        } else if (last_number >= 0) {   // a later number wins (an array's index came first)
                            numbers[static_cast<size_t>(had - order.begin())] = static_cast<int>(last_number);
                        }
                    }
                }
            } else if ((op & 0xFC) == 0xC0 && t1 == 2) {
                u32 v = 0;
                if (f.u32At(a + 4, v) && v < 100000) number = v;
            } else if (op == 0x84 && t1 == 0xF) {   // pushi.e
                const int16_t v = static_cast<int16_t>(w & 0xFFFF);
                if (v >= 0) number = v;
            }
            if (op != 0x07) last_number = number;   // conv keeps the value
            a += instrSize(w);
        }
        // Every id, each with its own number: the best table; else the first that orders them all.
        bool numbered = !numbers.empty();
        for (size_t i = 0; i < numbers.size() && numbered; ++i) {
            numbered = numbers[i] >= 0;
            for (size_t j = 0; j < i && numbered; ++j) numbered = numbers[j] != numbers[i];
        }
        const bool have_numbered = !out.numbers.empty() && out.numbers[0] >= 0;
        if (order.size() == out.ids.size() && (out.order.empty() || (numbered && !have_numbered))) {
            if (!numbered) numbers.assign(order.size(), -1);
            out.order = order;
            out.numbers = numbers;
            out.order_from.clear();
            u32 name_off = 0;
            if (bi < blob_entry.size() && blob_entry[bi] && f.u32At(blob_entry[bi], name_off)) out.order_from = f.str(name_off);
        }
    }
    // Numbers only when every id has its own, all different.
    for (size_t i = 0; i < out.numbers.size(); ++i) {
        bool bad = out.numbers[i] < 0;
        for (size_t j = 0; j < i && !bad; ++j) bad = out.numbers[j] == out.numbers[i];
        if (bad) {
            out.numbers.assign(out.order.size(), -1);
            break;
        }
    }
    if (!out.order.empty()) {
        out.log.push_back("id order from " + (out.order_from.empty() ? std::string("a code entry") : out.order_from) +
                          (out.numbers.empty() || out.numbers[0] < 0 ? "" : ", with a number for each id"));
    }
    return out;
}

} // namespace gmvm
