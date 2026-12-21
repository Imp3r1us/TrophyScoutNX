#include "json.h"

#include <cstdio>
#include <cstdlib>

namespace json {

Value Value::str(const std::string& v) {
    Value x;
    x.type = String;
    x.s = v;
    return x;
}
Value Value::num(const std::string& literal) {
    Value x;
    x.type = Number;
    x.s = literal;
    return x;
}
Value Value::boolean(bool v) {
    Value x;
    x.type = Bool;
    x.b = v;
    return x;
}
Value Value::object() {
    Value x;
    x.type = Object;
    return x;
}
Value Value::array() {
    Value x;
    x.type = Array;
    return x;
}

const Value* Value::get(const std::string& key) const {
    if (type != Object) return nullptr;
    for (const auto& m : members) {
        if (m.first == key) return &m.second;
    }
    return nullptr;
}
Value* Value::get(const std::string& key) {
    if (type != Object) return nullptr;
    for (auto& m : members) {
        if (m.first == key) return &m.second;
    }
    return nullptr;
}
Value& Value::set(const std::string& key, const Value& v) {
    if (Value* have = get(key)) {
        *have = v;
        return *have;
    }
    members.emplace_back(key, v);
    return members.back().second;
}
bool Value::erase(const std::string& key) {
    for (size_t i = 0; i < members.size(); ++i) {
        if (members[i].first == key) {
            members.erase(members.begin() + static_cast<long>(i));
            return true;
        }
    }
    return false;
}
std::string Value::text(const std::string& key) const {
    const Value* v = get(key);
    return v && v->type == String ? v->s : std::string();
}

namespace {

struct Parser {
    const std::string& in;
    size_t at = 0;
    std::string why;
    int depth = 0;

    void space() {
        while (at < in.size() && (in[at] == ' ' || in[at] == '\t' || in[at] == '\n' || in[at] == '\r')) ++at;
    }
    bool fail(const char* what) {
        if (why.empty()) {
            char b[96];
            std::snprintf(b, sizeof(b), "%s at byte %zu", what, at);
            why = b;
        }
        return false;
    }
    static void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) {
            o += static_cast<char>(cp);
        } else if (cp < 0x800) {
            o += static_cast<char>(0xC0 | (cp >> 6));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            o += static_cast<char>(0xE0 | (cp >> 12));
            o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            o += static_cast<char>(0xF0 | (cp >> 18));
            o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(unsigned& v) {
        if (at + 4 > in.size()) return fail("short \\u escape");
        v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in[at++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }
    bool string(std::string& o) {
        ++at;   // "
        while (at < in.size()) {
            const char c = in[at++];
            if (c == '"') return true;
            if (c != '\\') {
                o += c;
                continue;
            }
            if (at >= in.size()) break;
            const char e = in[at++];
            switch (e) {
            case '"': o += '"'; break;
            case '\\': o += '\\'; break;
            case '/': o += '/'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'n': o += '\n'; break;
            case 'r': o += '\r'; break;
            case 't': o += '\t'; break;
            case 'u': {
                unsigned cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00 && at + 6 <= in.size() && in[at] == '\\' && in[at + 1] == 'u') {
                    at += 2;
                    unsigned lo = 0;
                    if (!hex4(lo)) return false;
                    if (lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else {   // a high surrogate not followed by a low one: keep the second escape as it is
                        utf8(o, 0xFFFD);
                        cp = lo;
                    }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;   // lone surrogate: not valid UTF-8
                utf8(o, cp);
                break;
            }
            default: return fail("bad escape");
            }
        }
        return fail("unterminated string");
    }
    bool value(Value& v) {
        if (++depth > 64) return fail("too deep");
        space();
        if (at >= in.size()) return fail("unexpected end");
        const char c = in[at];
        bool ok = true;
        if (c == '{') {
            v = Value::object();
            ++at;
            space();
            if (at < in.size() && in[at] == '}') {
                ++at;
            } else {
                for (;;) {
                    space();
                    if (at >= in.size() || in[at] != '"') { ok = fail("expected a key"); break; }
                    std::string key;
                    if (!string(key)) { ok = false; break; }
                    space();
                    if (at >= in.size() || in[at] != ':') { ok = fail("expected ':'"); break; }
                    ++at;
                    Value m;
                    if (!value(m)) { ok = false; break; }
                    v.members.emplace_back(key, std::move(m));
                    space();
                    if (at < in.size() && in[at] == ',') { ++at; continue; }
                    if (at < in.size() && in[at] == '}') { ++at; break; }
                    ok = fail("expected ',' or '}'");
                    break;
                }
            }
        } else if (c == '[') {
            v = Value::array();
            ++at;
            space();
            if (at < in.size() && in[at] == ']') {
                ++at;
            } else {
                for (;;) {
                    Value m;
                    if (!value(m)) { ok = false; break; }
                    v.items.push_back(std::move(m));
                    space();
                    if (at < in.size() && in[at] == ',') { ++at; continue; }
                    if (at < in.size() && in[at] == ']') { ++at; break; }
                    ok = fail("expected ',' or ']'");
                    break;
                }
            }
        } else if (c == '"') {
            v = Value::str("");
            ok = string(v.s);
        } else if (in.compare(at, 4, "true") == 0) {
            v = Value::boolean(true);
            at += 4;
        } else if (in.compare(at, 5, "false") == 0) {
            v = Value::boolean(false);
            at += 5;
        } else if (in.compare(at, 4, "null") == 0) {
            v = Value();
            at += 4;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            const size_t from = at;
            while (at < in.size() && (in[at] == '-' || in[at] == '+' || in[at] == '.' || in[at] == 'e' || in[at] == 'E' ||
                                      (in[at] >= '0' && in[at] <= '9'))) {
                ++at;
            }
            v = Value::num(in.substr(from, at - from));
        } else {
            ok = fail("unexpected character");
        }
        --depth;
        return ok;
    }
};

void quote(std::string& o, const std::string& s) {
    o += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            } else {
                o += static_cast<char>(c);
            }
        }
    }
    o += '"';
}

bool flat(const Value& v) {
    if (v.type == Value::Array) {
        for (const auto& x : v.items) {
            if (x.type == Value::Array || x.type == Value::Object) return false;
        }
        return v.items.size() <= 16;
    }
    if (v.type == Value::Object) {
        if (v.members.size() > 6) return false;
        for (const auto& m : v.members) {
            if (m.second.type == Value::Array || (m.second.type == Value::Object && !flat(m.second))) return false;
        }
        return true;
    }
    return true;
}

void emit(std::string& o, const Value& v, int indent) {
    switch (v.type) {
    case Value::Null: o += "null"; return;
    case Value::Bool: o += v.b ? "true" : "false"; return;
    case Value::Number: o += v.s; return;
    case Value::String: quote(o, v.s); return;
    case Value::Array:
    case Value::Object: break;
    }
    const bool obj = v.type == Value::Object;
    const size_t n = obj ? v.members.size() : v.items.size();
    if (n == 0) {
        o += obj ? "{}" : "[]";
        return;
    }
    const bool one_line = flat(v);
    o += obj ? '{' : '[';
    for (size_t i = 0; i < n; ++i) {
        if (i) o += ',';
        if (one_line) {
            if (i || obj) o += ' ';
        } else {
            o += '\n';
            o.append(static_cast<size_t>(indent + 2), ' ');
        }
        if (obj) {
            quote(o, v.members[i].first);
            o += ": ";
            emit(o, v.members[i].second, indent + 2);
        } else {
            emit(o, v.items[i], indent + 2);
        }
    }
    if (one_line) {
        if (obj) o += ' ';
    } else {
        o += '\n';
        o.append(static_cast<size_t>(indent), ' ');
    }
    o += obj ? '}' : ']';
}

} // namespace

bool parse(const std::string& in, Value& out, std::string& why) {
    Parser p{in, 0, std::string(), 0};
    size_t start = 0;
    if (in.compare(0, 3, "\xEF\xBB\xBF") == 0) start = 3;   // UTF-8 BOM
    p.at = start;
    if (!p.value(out)) {
        why = p.why;
        return false;
    }
    p.space();
    if (p.at != in.size()) {
        why = "text after the JSON value";
        return false;
    }
    return true;
}

std::string write(const Value& v) {
    std::string o;
    emit(o, v, 0);
    o += '\n';
    return o;
}

} // namespace json
