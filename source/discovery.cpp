#include "discovery.h"

#include "reflist.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace discovery {

namespace {

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

std::string hex(u64 v) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

// Words of an identifier: separators and case changes split ("SetAchievementUnlocked" -> set achievement unlocked).
std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&]() {
        if (!cur.empty()) out.push_back(lower(cur));
        cur.clear();
    };
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool up = c >= 'A' && c <= 'Z', low = c >= 'a' && c <= 'z', dig = c >= '0' && c <= '9';
        if (!up && !low && !dig) {
            flush();
            continue;
        }
        if (up && !cur.empty()) {
            const char p = cur.back();
            const bool next_low = i + 1 < s.size() && s[i + 1] >= 'a' && s[i + 1] <= 'z';
            if ((p >= 'a' && p <= 'z') || (p >= '0' && p <= '9') || ((p >= 'A' && p <= 'Z') && next_low)) flush();
        }
        cur += c;
    }
    flush();
    return out;
}

bool has(const std::vector<std::string>& t, std::initializer_list<const char*> words, std::string& which) {
    for (const auto& x : t) {
        for (const char* w : words) {
            if (x == w) {
                which = x;
                return true;
            }
        }
    }
    return false;
}

bool achievementToken(const std::vector<std::string>& t) {
    for (const auto& x : t) {
        if (analyzer::achievementWord(x)) return true;
    }
    return false;
}

// The method part of "Ns.Class.Method(param)" / "Scope::Name(...)" / "gml_Script_x".
void splitName(const std::string& full, std::string& owner, std::string& name) {
    std::string s = full.substr(0, full.find('('));
    size_t cut = s.rfind("::");
    size_t len = 2;
    if (cut == std::string::npos) {
        cut = s.rfind('.');
        len = 1;
    }
    if (cut == std::string::npos) {
        owner.clear();
        name = s;
    } else {
        owner = s.substr(0, cut);
        name = s.substr(cut + len);
    }
}

bool otherPlatformOwner(const std::string& owner) {
    for (const auto& x : tokens(owner)) {
        static const char* const kStores[] = {"steam", "xbox", "gdk", "psn", "ps4", "ps5", "orbis", "prospero", "gog",
                                              "galaxy", "epic", "eos", "stadia", "uwp", "origin"};
        for (const char* st : kStores) {
            if (x == st) return true;
        }
    }
    return false;
}

} // namespace

const char* roleName(Role r) {
    static const char* const k[] = {"unlock", "progress", "query", "reset", "restore", "ui", "event_proxy", "unknown"};
    return k[static_cast<int>(r)];
}

const char* stateName(CodeState s) {
    static const char* const k[] = {"called", "called_stub", "pointer_only", "uncalled", "stripped", "inaccessible", "unknown"};
    return k[static_cast<int>(s)];
}

Role classify(const std::string& method, std::string& reason) {
    std::string owner, name;
    splitName(method, owner, name);
    const std::vector<std::string> t = tokens(name);
    const bool ach = achievementToken(t) || achievementToken(tokens(owner));
    std::string w;
    // Order matters: "IsUnlocked" asks, "ResetAchievements" resets, "ShowAchievementUnlocked" shows.
    // (hook::queryName is wider: every "not an unlock" name, show / load / reset included.)
    const std::string ln = lower(name);
    if ((!t.empty() && has({t[0]}, {"is", "has", "get", "can", "was", "did", "should", "query", "fetch", "are"}, w)) ||
        ln.find("isunlocked") != std::string::npos || ln.find("isachiev") != std::string::npos) {
        reason = "asks (\"" + (w.empty() ? name : w) + "\")";
        return Role::Query;
    }
    if (hook::resyncName(name)) {
        reason = "resends earned achievements (\"" + name + "\")";
        return Role::Restore;
    }
    // Lifecycle words count only as the first word ("StartBossFight" is an event, "Start" a Unity callback).
    if (has(t, {"reset", "clear", "wipe", "erase", "delete", "revoke", "relock", "init", "initialize", "initialise"}, w) ||
        (!t.empty() && has({t[0]}, {"lock", "setup", "load", "deserialize", "read", "restore", "sync", "awake", "start", "ctor", "cctor"}, w) &&
         (t.size() == 1 || ach))) {
        reason = "manages state (\"" + w + "\")";
        return Role::Reset;
    }
    if (has(t, {"show", "display", "popup", "pop", "notify", "notification", "toast", "banner", "ui", "widget", "panel",
                "menu", "screen", "view", "icon", "hud", "draw", "render", "animate", "sprite", "tooltip"}, w) ||
        (!t.empty() && t[0] == "on" && ach)) {
        reason = w.empty() ? "notification callback (\"On...\": runs after an unlock elsewhere)" : "presents (\"" + w + "\")";
        return Role::Ui;
    }
    if (has(t, {"unlock", "award", "grant", "earn", "trigger", "give", "achieve", "report", "post", "submit", "complete",
                "write", "set", "send", "activate"}, w) && (ach || w == "unlock" || w == "award" || w == "grant" || w == "earn")) {
        reason = "unlocks (\"" + w + "\"" + (ach ? " + achievement word" : "") + ")";
        return Role::Unlock;
    }
    if (has(t, {"progress", "increment", "inc", "add", "stat", "stats", "counter", "count", "indicate", "update"}, w) && ach) {
        reason = "updates progress (\"" + w + "\")";
        return Role::Progress;
    }
    if (!ach && hook::eventScore(name) > 0) {
        reason = "sounds like a gameplay event";
        return Role::EventProxy;
    }
    reason = ach ? "about achievements, no verb that says what it does" : "no achievement or event word";
    return Role::Unknown;
}

std::vector<FunctionCandidate> fromResult(const hook::Result& r) {
    std::vector<FunctionCandidate> out;
    auto find = [&](const std::string& fn, u64 addr) -> FunctionCandidate* {
        for (auto& c : out) {
            if (c.function == fn && (!addr || !c.address || c.address == addr)) return &c;
        }
        return nullptr;
    };
    auto add = [&](const std::string& fn) -> FunctionCandidate& {
        FunctionCandidate c;
        c.function = fn;
        std::string name;
        splitName(fn, c.owner, name);
        c.role = classify(fn, c.role_reason);
        out.push_back(c);
        return out.back();
    };
    // What the hook would record and how.
    std::string type, why;
    if (r.record) {
        type = "run counter (recording)";
        why = "counts each run in a u8; the console's check compares runs between checks";
    } else if (r.enum_name.find("events") != std::string::npos) {
        type = "event bit";
        why = "sets its events line's bit when it runs";
    } else if (r.by_name) {
        type = "bit by name hash";
        why = "hashes the id it is passed and sets the bit of the matching known name";
    } else {
        type = "bit by number";
        why = "sets bit <value> of the id register";
    }
    const size_t keep_record = 40;   // recordings hook hundreds of functions: the report keeps the first ones
    for (size_t i = 0; i < r.hooks.size(); ++i) {
        if (r.record && i >= keep_record) break;
        const hook::Target& t = r.hooks[i];
        FunctionCandidate& c = add(t.method);
        c.address = t.address;
        c.selected = true;
        c.hook_type = t.id_field >= 0 ? "bit by object id field hash" : type;
        c.hook_reason = t.id_field >= 0 ? "reads the id string at +" + hex(static_cast<u64>(t.id_field)) + " of the object in x" +
                                              std::to_string(t.arg_register) + ", hashes it, sets the matching bit"
                                        : why;
        if (r.record) {
            c.id_source = "none (counts runs)";
            if (c.role == Role::Unknown) c.role = Role::EventProxy, c.role_reason = "recorded as a possible event";
        } else if (t.id_field >= 0) {
            c.id_source = "object field +" + hex(static_cast<u64>(t.id_field)) + " of x" + std::to_string(t.arg_register);
        } else if (!r.by_name && !r.enum_name.empty() && r.enum_name.find("Int32") == std::string::npos &&
                   r.enum_name.find("number") == std::string::npos) {
            c.id_source = "enum " + r.enum_name + " in w" + std::to_string(t.arg_register);
        } else {
            c.id_source = std::string(r.by_name ? "name" : "number") + " in " + (r.by_name ? "x" : "w") + std::to_string(t.arg_register);
        }
        if (t.require_true >= 0) c.risks.push_back("counts only when w" + std::to_string(t.require_true) + " is true");
    }
    for (const auto& l : r.log) {
        if (out.size() >= kMaxCandidates) break;
        if (l.rfind("  candidate ", 0) == 0) {
            const std::string rest = l.substr(12);
            const size_t at = rest.rfind(" at 0x");
            if (at == std::string::npos) continue;
            const std::string fn = rest.substr(0, at);
            const u64 addr = std::strtoull(rest.c_str() + at + 4, nullptr, 16);
            const size_t paren = rest.find(" (", at);
            const std::string detail = paren == std::string::npos ? "" : rest.substr(paren + 2, rest.size() - paren - 3);
            FunctionCandidate* c = find(fn, addr);
            if (!c) {
                c = &add(fn);
                c->address = addr;
                c->finder_note = "candidate, not chosen (another enum / kind ranked first, or no room)";
            }
            if (c->id_source.empty() || !c->selected) {
                if (detail.find("achievement object") != std::string::npos) c->id_source = detail;
                else if (detail.find("string id") != std::string::npos) c->id_source = "string id" + detail.substr(9);
                else if (detail.find("number id") != std::string::npos) c->id_source = "number";
                else if (detail.find("thunk") != std::string::npos) c->id_source = "Unreal reflection: " + detail;
                else if (c->id_source.empty() && !r.enum_name.empty()) c->id_source = "enum " + r.enum_name;
            }
            if (detail.find("empty stub") != std::string::npos) c->risks.push_back("its body is empty on Switch (still called)");
            continue;
        }
        const bool left = l.rfind("  left out ", 0) == 0, kept = l.rfind("  kept ", 0) == 0;
        if (!left && !kept) continue;
        const std::string rest = l.substr(left ? 11 : 7);
        // "<what>: <reason>": the method may hold ": " in its parameters only rarely; split at the last "): " else the first ": ".
        size_t colon = rest.find("): ");
        colon = colon == std::string::npos ? rest.find(": ") : colon + 1;
        if (colon == std::string::npos) continue;
        const std::string fn = rest.substr(0, colon), why_l = rest.substr(colon + 2);
        FunctionCandidate* c = find(fn, 0);
        if (!c) c = &add(fn);
        if (kept) {
            c->finder_note = "kept: " + why_l;
            continue;
        }
        if (c->selected) continue;
        c->finder_note = "left out: " + why_l;
        if (why_l.find("no code on Switch") != std::string::npos || why_l == "abstract") c->state = CodeState::Stripped;
        else if (why_l.find("PC-relative") != std::string::npos || why_l.find("shared") != std::string::npos ||
                 why_l.find("no method table") != std::string::npos || why_l.find("can't be moved") != std::string::npos)
            c->state = CodeState::Inaccessible;
        else if (why_l.find("nothing calls it") != std::string::npos || why_l.find("disabled on Switch") != std::string::npos)
            c->state = CodeState::Uncalled;
        if (why_l.find("asks") != std::string::npos || why_l.find("test its result") != std::string::npos) {
            c->role = Role::Query;
            c->role_reason = "the finder: " + why_l;
        } else if (why_l == "UI") {
            c->role = Role::Ui;
            c->role_reason = "the finder: UI";
        }
    }
    return out;
}

void addFacts(std::vector<FunctionCandidate>& cs, const std::vector<hook::CodeFacts>& facts) {
    for (auto& c : cs) {
        if (!c.address) continue;
        for (const auto& f : facts) {
            if (f.address != c.address || !f.in_text) continue;
            c.facts = f;
            c.has_facts = true;
            const bool reached = f.direct_calls + f.tail_calls > 0;
            if (c.state == CodeState::Stripped || c.state == CodeState::Inaccessible) break;
            c.state = reached ? (f.stub ? CodeState::CalledStub : CodeState::Called) : f.pointers ? CodeState::PointerOnly : CodeState::Uncalled;
            break;
        }
    }
}

void rank(std::vector<FunctionCandidate>& cs, const hook::Result& r, size_t matched) {
    for (auto& c : cs) {
        c.evidence.clear();
        auto ev = [&](int w, const std::string& what) { c.evidence.push_back({w, what}); };
        // The finder's filters: typed id parameter, code in this main, movable first instruction, room.
        if (c.selected) ev(2, "hooked by the " + std::string(r.record ? "recording" : "finder") + " after its checks (code in this build, movable entry)");
        // How the id reaches it.
        const std::string& s = c.id_source;
        if (s.rfind("enum", 0) == 0 || s.find("Unreal reflection") != std::string::npos) ev(2, "its parameter is typed as the achievement enum");
        else if (s.find("object field") != std::string::npos || s.find("achievement object") != std::string::npos)
            ev(2, "takes an achievement object whose id field was located");
        else if (s.rfind("string", 0) == 0 || s.rfind("name", 0) == 0) ev(1, "takes a string id");
        else if (s.rfind("number", 0) == 0) ev(1, "takes a numeric id");
        // The name: one piece of evidence, small on purpose.
        switch (c.role) {
        case Role::Unlock: ev(1, "name " + c.role_reason); break;
        case Role::Progress: ev(0, "name " + c.role_reason + ": fires on progress, maybe before the unlock"); break;
        case Role::Query: ev(-4, "name " + c.role_reason + ": reads state, doesn't change it"); break;
        case Role::Reset: ev(-3, "name " + c.role_reason + ": may set or clear many at once"); break;
        case Role::Restore: ev(-1, "name " + c.role_reason + ": resends old unlocks (useful for resync, not for new ones)"); break;
        case Role::Ui: ev(-2, "name " + c.role_reason + ": presentation, may run without an unlock or not at all"); break;
        case Role::EventProxy: ev(0, "name " + c.role_reason + ": an event, not an achievement (needs a recording to tie it to one)"); break;
        case Role::Unknown: ev(0, "name " + c.role_reason); break;
        }
        if (otherPlatformOwner(c.owner)) {
            if (c.finder_note.rfind("kept", 0) == 0) ev(0, "another platform's code, but the game calls it on Switch");
            else ev(-2, "another platform's code (" + c.owner + ")");
        }
        // How main reaches it.
        if (c.has_facts) {
            const hook::CodeFacts& f = c.facts;
            const u32 calls = f.direct_calls + f.tail_calls;
            if (calls == 0 && f.pointers == 0) ev(-4, "nothing in main calls it or points to it");
            else if (calls == 0) ev(0, "reached only through " + std::to_string(f.pointers) + " pointer(s) (virtual / method table / delegate)");
            else if (calls > 200) ev(-2, "called from " + std::to_string(calls) + " places: generic, events would be noise");
            else ev(2, "called from " + std::to_string(calls) + " place(s)");
            if (f.direct_calls >= 2 && f.tested_after * 2 > f.direct_calls)
                ev(-3, std::to_string(f.tested_after) + " of " + std::to_string(f.direct_calls) + " callers test its result at once (a check)");
            if (f.stub && calls) ev(1, "its body is empty on Switch but still called: the port stubbed the platform layer, the call survives");
            if (f.stub && !calls) ev(-1, "empty body and no caller");
        } else if (c.state == CodeState::Stripped) {
            ev(-5, "no code on Switch: " + c.finder_note.substr(c.finder_note.find(':') + 2));
        } else if (c.state == CodeState::Inaccessible) {
            ev(-2, "code can't be hooked as is: " + c.finder_note.substr(c.finder_note.find(':') + 2));
        } else if (c.state == CodeState::Uncalled) {
            ev(-4, "the finder found no caller on Switch");
        }
        if (c.selected && !r.record && !r.achievements.empty()) {
            if (matched) ev(2, std::to_string(matched) + " of its " + std::to_string(r.achievements.size()) + " ids match an external list by id");
            else if (r.by_name) c.risks.push_back("no hooked name matches an external list: bits may never be set for listed achievements");
        }
        c.score = 0;
        bool beyond_name = false;
        for (const auto& e : c.evidence) {
            c.score += e.weight;
            beyond_name = beyond_name || (e.weight > 0 && e.what.rfind("name ", 0) != 0);
        }
        // Confidence: static evidence only. A name alone stays "low" at best.
        if (c.score >= 7 && c.selected && c.has_facts) c.confidence = "high";
        else if (c.score >= 4 && beyond_name) c.confidence = "medium";
        else if (c.score >= 1) c.confidence = "low";
        else c.confidence = "none";
        if (!beyond_name && c.confidence != "none") c.confidence = "low";
        // Risks every hook carries until tested.
        if (c.selected && c.has_facts && c.facts.direct_calls + c.facts.tail_calls > 50 && c.role != Role::EventProxy)
            c.risks.push_back("many callers: confirm it runs only on unlocks");
        if (c.selected && c.state == CodeState::PointerOnly) c.risks.push_back("no direct caller: confirm it runs at all (recording)");
        // Next action.
        if (c.selected && r.record) c.next_action = "install the recording, then compare labelled checks around one achievement";
        else if (c.selected) c.next_action = "install, earn one achievement, check the bit with -, then record the result in validation.txt";
        else if (c.state == CodeState::Stripped) c.next_action = "none on Switch: the code is gone; look for its callers' events instead";
        else if (c.state == CodeState::Uncalled) c.next_action = "dead on Switch: only useful as a resync target or through its callers' events";
        else if (c.role == Role::Query || c.role == Role::Reset || c.role == Role::Ui) c.next_action = "not a hook target";
        else if (c.state == CodeState::Inaccessible) c.next_action = "a hook here needs another entry point (its caller, or a later instruction)";
        else c.next_action = "inspect callers and arguments (Ghidra), or add it to a recording";
    }
    std::stable_sort(cs.begin(), cs.end(), [](const FunctionCandidate& a, const FunctionCandidate& b) {
        if (a.selected != b.selected) return a.selected;
        return a.score > b.score;
    });
}

json::Value toJson(const std::vector<FunctionCandidate>& cs, size_t max) {
    json::Value a = json::Value::array();
    int rk = 0;
    for (const auto& c : cs) {
        if (a.items.size() >= max) break;
        json::Value x = json::Value::object();
        x.set("rank", json::Value::num(std::to_string(++rk)));
        x.set("function", json::Value::str(c.function));
        x.set("owner", json::Value::str(c.owner));
        x.set("address", json::Value::str(c.address ? "main+" + hex(c.address) : ""));
        x.set("id_source", json::Value::str(c.id_source));
        x.set("role", json::Value::str(roleName(c.role)));
        x.set("role_reason", json::Value::str(c.role_reason));
        x.set("state", json::Value::str(stateName(c.state)));
        if (c.has_facts) {
            json::Value f = json::Value::object();
            f.set("first_instruction", json::Value::str(hex(c.facts.first)));
            f.set("direct_calls", json::Value::num(std::to_string(c.facts.direct_calls)));
            f.set("tail_calls", json::Value::num(std::to_string(c.facts.tail_calls)));
            f.set("pointers", json::Value::num(std::to_string(c.facts.pointers)));
            f.set("callers_testing_result", json::Value::num(std::to_string(c.facts.tested_after)));
            f.set("empty_body", json::Value::boolean(c.facts.stub));
            f.set("instructions", json::Value::num(std::to_string(c.facts.length)));
            f.set("calls_out", json::Value::num(std::to_string(c.facts.calls_out)));
            x.set("code", f);
        }
        x.set("selected", json::Value::boolean(c.selected));
        x.set("finder_note", json::Value::str(c.finder_note));
        x.set("hook_type", json::Value::str(c.hook_type));
        x.set("hook_reason", json::Value::str(c.hook_reason));
        json::Value ev = json::Value::array();
        for (const auto& e : c.evidence) {
            json::Value y = json::Value::object();
            y.set("weight", json::Value::num(std::to_string(e.weight)));
            y.set("what", json::Value::str(e.what));
            ev.items.push_back(y);
        }
        x.set("evidence", ev);
        json::Value rs = json::Value::array();
        for (const auto& s : c.risks) rs.items.push_back(json::Value::str(s));
        x.set("risks", rs);
        x.set("score", json::Value::num(std::to_string(c.score)));
        x.set("confidence", json::Value::str(c.confidence));
        x.set("next_action", json::Value::str(c.next_action));
        a.items.push_back(x);
    }
    return a;
}

std::vector<std::string> toLines(const std::vector<FunctionCandidate>& cs, size_t max) {
    std::vector<std::string> out;
    for (size_t i = 0; i < cs.size() && i < max; ++i) {
        const auto& c = cs[i];
        out.push_back(std::to_string(i + 1) + ". " + (c.selected ? "[hooked] " : "") + c.function + (c.address ? " @ " + hex(c.address) : "") +
                      ": " + roleName(c.role) + ", " + stateName(c.state) + ", score " + std::to_string(c.score) + " (" + c.confidence + ")");
    }
    return out;
}

// ---- external achievements --------------------------------------------------------------------------------------

const char* const kOutcomes[5] = {"confirmed_identifier", "inferred_strong", "ambiguous", "no_evidence", "likely_absent"};

std::vector<Mapping> mapReference(const Analysis& a) {
    std::vector<Mapping> out;
    std::vector<std::string> found;
    size_t enum_members = 0;
    std::string enum_name;
    for (const auto& e : a.achievement_enums) {
        for (const auto& m : e.members) found.push_back(m.name);
        if (e.members.size() > enum_members) {
            enum_members = e.members.size();
            enum_name = e.name;
        }
    }
    for (const auto& s : a.achievement_ids) found.push_back(s.text);
    size_t solid = 0;
    for (const auto& x : a.reference) solid += x.how == "id" || x.how == "name" || x.how == "text" || x.how == "number";
    // A complete set to compare with: an achievement enum, or most of the list already matched solidly.
    const bool complete = enum_members >= 2 || (a.reference.size() >= 4 && solid * 2 >= a.reference.size());
    for (const auto& x : a.reference) {
        Mapping m;
        m.id = x.id;
        m.name = x.name;
        m.internal = x.found;
        m.how = x.how;
        m.sightings = x.seen_count;
        if (!x.found.empty()) {
            if (x.how == "id") {
                m.outcome = kOutcomes[0];
                m.reason = "the Switch build has the same id (" + x.found + ")";
            } else if (x.how == "name" || x.how == "text" || x.how == "number") {
                m.outcome = kOutcomes[1];
                m.reason = x.how == "name"   ? "the Switch identifier " + x.found + " spells its name"
                           : x.how == "text" ? "its name / description sits next to the game's key " + x.found + " in the game's files"
                                             : "same position in a numbered list (" + x.found + ")";
            } else {
                // Words agree: strong only with its text seen in the game too, and no other identifier as close.
                reflist::Entry e{x.id, x.name, x.desc, x.hidden};
                std::string how;
                const int best = reflist::similarity(x.found, e, how);
                for (const auto& f : found) {
                    if (f == x.found) continue;
                    std::string h2;
                    if (reflist::similarity(f, e, h2) >= best && best > 0) m.alternatives.push_back(f);
                }
                if (m.alternatives.empty() && x.seen_count > 0) {
                    m.outcome = kOutcomes[1];
                    m.reason = "words agree with " + x.found + " and its text is seen " + std::to_string(x.seen_count) + " time(s) in the game";
                } else {
                    m.outcome = kOutcomes[2];
                    m.reason = m.alternatives.empty() ? "only word similarity with " + x.found + " (its text is not seen in the game)"
                                                      : std::to_string(m.alternatives.size() + 1) + " identifiers fit equally well";
                }
            }
        } else if (x.seen_count > 0) {
            m.outcome = kOutcomes[2];
            m.reason = "its id / name / description is seen " + std::to_string(x.seen_count) + " time(s) (" +
                       (x.seen.empty() ? std::string("?") : x.seen[0].where) + ") but no Switch identifier matches it" +
                       (x.key.empty() ? "" : "; the game's key beside it: " + x.key);
        } else if (complete) {
            m.outcome = kOutcomes[4];
            m.reason = enum_members >= 2 ? "not in the game's achievement enum " + enum_name + " (" + std::to_string(enum_members) +
                                               " members) and never mentioned in main or the game's files"
                                         : std::to_string(solid) + " of " + std::to_string(a.reference.size()) +
                                               " entries matched the build, this one nowhere";
        } else {
            m.outcome = kOutcomes[3];
            m.reason = "nothing in the analyzed build names it" +
                       std::string(found.empty() ? " (the build has no achievement identifiers to compare with)" : "");
        }
        out.push_back(m);
    }
    return out;
}

json::Value mappingJson(const std::vector<Mapping>& ms) {
    json::Value o = json::Value::object();
    json::Value counts = json::Value::object();
    for (const char* k : kOutcomes) {
        size_t n = 0;
        for (const auto& m : ms) n += m.outcome == k;
        counts.set(k, json::Value::num(std::to_string(n)));
    }
    o.set("counts", counts);
    json::Value a = json::Value::array();
    for (const auto& m : ms) {
        json::Value x = json::Value::object();
        x.set("id", json::Value::str(m.id));
        x.set("name", json::Value::str(m.name));
        x.set("outcome", json::Value::str(m.outcome));
        x.set("internal", json::Value::str(m.internal));
        x.set("how", json::Value::str(m.how));
        x.set("reason", json::Value::str(m.reason));
        x.set("sightings", json::Value::num(std::to_string(m.sightings)));
        json::Value alt = json::Value::array();
        for (const auto& s : m.alternatives) alt.items.push_back(json::Value::str(s));
        x.set("alternatives", alt);
        a.items.push_back(x);
    }
    o.set("entries", a);
    o.set("note", json::Value::str("An external list says what the achievement is on another platform. It is not proof that it exists "
                                   "or can be earned in this Switch build."));
    return o;
}

} // namespace discovery
