// level5::buildTable (a template: the handler lookup is the caller's).
#pragma once

namespace level5 {

template <typename HandlerOf>
bool buildTable(const std::vector<Rule>& rules, HandlerOf handler, Table& out, std::string& why) {
    out = Table();
    auto put = [&](u32 v) {
        for (int i = 0; i < 4; ++i) out.bytes.push_back(static_cast<u8>(v >> (8 * i)));
    };
    auto index = [&](const std::string& f, int trophy, u32& idx) {
        for (size_t k = 0; k < out.names.size(); ++k) {
            if (out.names[k] == f) {
                idx = static_cast<u32>(k);
                return true;
            }
        }
        const u32 h = handler(f);
        if (!h) {
            why = "trophy " + std::to_string(trophy) + ": no function " + f + " in main";
            return false;
        }
        if (out.names.size() >= 32) {
            why = "more than 32 functions";
            return false;
        }
        out.names.push_back(f);
        out.handlers.push_back(h);
        idx = static_cast<u32>(out.names.size() - 1);
        return true;
    };
    for (const auto& r : rules) {
        if (r.trophy < 0 || r.trophy > 255 || r.terms.empty()) {
            why = "trophy " + std::to_string(r.trophy) + ": out of range or no condition";
            return false;
        }
        for (size_t k = 0; k < r.terms.size(); ++k) {
            const Term& t = r.terms[k];
            u32 fn = 0, rhs = t.rhs;
            if (!index(t.lhs.func, r.trophy, fn)) return false;
            if (t.rhs_call) {
                if (t.rhs_c.args != t.lhs.args) {
                    why = "trophy " + std::to_string(r.trophy) + ": the two calls of a comparison take different arguments";
                    return false;
                }
                if (!index(t.rhs_c.func, r.trophy, rhs)) return false;
            }
            if (t.lhs.args.size() > 2 || (t.lhs.args.size() > 1 && t.lhs.args[1] > 255)) {
                why = "trophy " + std::to_string(r.trophy) + ": more than 2 arguments, or a second one over 255";
                return false;
            }
            out.bytes.push_back(static_cast<u8>(fn | (t.lhs.args.size() << 6)));
            out.bytes.push_back(static_cast<u8>(t.op | (((k + 1 < r.terms.size()) ? 1 : 0) | (t.rhs_call ? 2 : 0)) << 4));
            out.bytes.push_back(static_cast<u8>(r.trophy));
            out.bytes.push_back(static_cast<u8>(t.lhs.args.size() > 1 ? t.lhs.args[1] : 0));
            put(t.lhs.args.empty() ? 0 : t.lhs.args[0]);
            put(rhs);
            ++out.count;
        }
        if (r.trophy > out.max_bit) out.max_bit = r.trophy;
    }
    if (!out.count) {
        why = "no rules";
        return false;
    }
    return true;
}

} // namespace level5
