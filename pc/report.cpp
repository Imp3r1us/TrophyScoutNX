#include "report.h"

#include <algorithm>
#include <cstdio>

namespace scout {

namespace {

const char* const kStatusNames[] = {
    "external_definition_found", "internal_identifier_found", "candidate_condition_found", "candidate_hook_found",
    "candidate_save_field_found", "generated", "tested_on_pc", "validated_on_switch", "manual_review_required",
    "unsupported",
};
const char* const kBasisNames[] = {"observed", "heuristic", "generated", "validated", "manual"};
const char* const kStageNames[] = {"completed", "skipped", "failed"};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return s;
}

bool oneOf(const std::string& s, const char* const* names, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (s == names[i]) return true;
    }
    return false;
}

} // namespace

const char* basisName(Basis b) { return kBasisNames[static_cast<int>(b)]; }
const char* statusName(Status s) { return kStatusNames[static_cast<int>(s)]; }
const char* stageStateName(StageState s) { return kStageNames[static_cast<int>(s)]; }

bool statusFromName(const std::string& n, Status& out) {
    for (size_t i = 0; i < sizeof(kStatusNames) / sizeof(kStatusNames[0]); ++i) {
        if (n == kStatusNames[i]) {
            out = static_cast<Status>(i);
            return true;
        }
    }
    return false;
}

std::string normKey(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') o += static_cast<char>(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) o += c;
    }
    for (const char* p : {"achievement", "trophy", "ach"}) {
        const std::string pre(p);
        if (o.size() > pre.size() + 1 && o.compare(0, pre.size(), pre) == 0) {
            o.erase(0, pre.size());
            break;
        }
    }
    return o;
}

bool hasStatus(const Candidate& c, Status s) { return std::find(c.statuses.begin(), c.statuses.end(), s) != c.statuses.end(); }

bool addStatus(Candidate& c, Status s, const Evidence& e, std::string& why) {
    why.clear();
    switch (s) {
    case Status::Generated:
        if (!hasStatus(c, Status::ExternalDefinitionFound) && !hasStatus(c, Status::InternalIdentifierFound) &&
            !hasStatus(c, Status::CandidateConditionFound) && !hasStatus(c, Status::CandidateHookFound) &&
            !hasStatus(c, Status::CandidateSaveFieldFound)) {
            why = "generated needs a definition, identifier, condition, hook or save field first";
        } else if (e.basis != Basis::Generated) {
            why = "generated needs generated evidence";
        }
        break;
    case Status::TestedOnPc:
    case Status::ValidatedOnSwitch:
        if (!hasStatus(c, Status::Generated)) why = std::string(statusName(s)) + " needs a generated rule or hook first";
        else if (e.basis != Basis::Validated) why = std::string(statusName(s)) + " needs a validation record";
        break;
    case Status::CandidateHookFound:
        if (e.basis == Basis::Validated) why = "a hook candidate is found, not validated: use validated_on_switch";
        break;
    default:
        break;
    }
    if (!why.empty()) return false;
    if (!hasStatus(c, s)) {
        c.statuses.push_back(s);
        std::sort(c.statuses.begin(), c.statuses.end());
    }
    if (!e.what.empty() || !e.ref.empty()) c.evidence.push_back(e);
    return true;
}

Candidate& Report::candidate(const std::string& id, const std::string& name) {
    const std::string k = normKey(id.empty() ? name : id);
    const std::string kn = normKey(name);
    for (auto& c : candidates) {
        if ((!k.empty() && c.key == k) || (!kn.empty() && normKey(c.name) == kn) ||
            (!id.empty() && !c.id.empty() && c.id == id)) {
            if (c.id.empty()) c.id = id;
            if (c.name.empty()) c.name = name;
            return c;
        }
    }
    Candidate c;
    c.key = k;
    c.id = id;
    c.name = name;
    candidates.push_back(c);
    return candidates.back();
}

const StageRun* Report::stage(const std::string& name) const {
    for (const auto& s : stages) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

json::Value jstr(const std::string& s) { return json::Value::str(s); }
json::Value jnum(long long n) { return json::Value::num(std::to_string(n)); }
json::Value jbool(bool b) { return json::Value::boolean(b); }
json::Value jstrs(const std::vector<std::string>& v) {
    json::Value a = json::Value::array();
    for (const auto& s : v) a.items.push_back(jstr(s));
    return a;
}
json::Value jevidence(const Evidence& e) {
    json::Value o = json::Value::object();
    o.set("basis", jstr(basisName(e.basis)));
    o.set("what", jstr(e.what));
    o.set("ref", jstr(e.ref));
    return o;
}

json::Value toJson(const Report& r) {
    json::Value o = json::Value::object();
    o.set("schema", jstr(kReportSchema));
    o.set("schema_version", jnum(kReportSchemaVersion));
    o.set("pipeline_version", jstr(kPipelineVersion));
    o.set("game", r.game);
    o.set("engine", r.engine);
    o.set("resources", r.resources);
    o.set("findings", r.findings);
    o.set("external_lists", r.external_lists);

    json::Value cands = json::Value::array();
    for (const auto& c : r.candidates) {
        json::Value x = json::Value::object();
        x.set("id", jstr(c.id));
        x.set("name", jstr(c.name));
        x.set("desc", jstr(c.desc));
        json::Value st = json::Value::array();
        for (Status s : c.statuses) st.items.push_back(jstr(statusName(s)));
        x.set("statuses", st);
        json::Value ev = json::Value::array();
        for (const auto& e : c.evidence) ev.items.push_back(jevidence(e));
        x.set("evidence", ev);
        x.set("sources", jstrs(c.sources));
        cands.items.push_back(x);
    }
    o.set("achievements", cands);
    o.set("hooks", r.hooks);
    o.set("save_analysis", r.save_analysis);

    json::Value stages = json::Value::array();
    for (const auto& s : r.stages) {
        json::Value x = json::Value::object();
        x.set("name", jstr(s.name));
        x.set("version", jnum(s.version));
        x.set("state", jstr(stageStateName(s.state)));
        x.set("reason", jstr(s.reason));
        stages.items.push_back(x);
    }
    o.set("stages", stages);
    o.set("errors", jstrs(r.errors));
    o.set("warnings", jstrs(r.warnings));
    o.set("missing_prerequisites", jstrs(r.missing_prerequisites));

    json::Value recs = json::Value::array();
    int rank = 0;
    for (const auto& x : r.recommendations) {
        json::Value y = json::Value::object();
        y.set("rank", jnum(++rank));
        y.set("tier", jnum(x.tier));
        y.set("action", jstr(x.action));
        y.set("reason", jstr(x.reason));
        y.set("evidence", jstrs(x.evidence));
        y.set("missing", jstrs(x.missing));
        recs.items.push_back(y);
    }
    o.set("recommendations", recs);

    // Validation: what was tested, exactly. "status" sums it up without merging different outcomes.
    json::Value val = json::Value::object();
    size_t sw = 0, pc = 0;
    for (const auto& v : r.validation) {
        if (v.result != "pass") continue;
        sw += v.kind == "switch";
        pc += v.kind == "pc";
    }
    val.set("status", jstr(sw ? "some_validated_on_switch" : pc ? "some_tested_on_pc" : "not_validated"));
    json::Value tests = json::Value::array();
    for (const auto& v : r.validation) {
        json::Value t = json::Value::object();
        t.set("kind", jstr(v.kind));
        t.set("achievement", jstr(v.achievement));
        t.set("result", jstr(v.result));
        t.set("date", jstr(v.date));
        t.set("procedure", jstr(v.procedure));
        tests.items.push_back(t);
    }
    val.set("tests", tests);
    json::Value checks = json::Value::array();
    for (const auto& c : r.checks) {
        json::Value t = json::Value::object();
        t.set("name", jstr(c.name));
        t.set("ok", jbool(c.ok));
        t.set("detail", jstr(c.detail));
        checks.items.push_back(t);
    }
    val.set("pipeline_checks", checks);
    o.set("validation", val);
    o.set("outputs", r.outputs);
    return o;
}

namespace {

void line(std::string& out, const std::string& s) {
    out += s;
    out += '\n';
}

std::string text(const json::Value& v) {
    if (v.type == json::Value::String || v.type == json::Value::Number) return v.s;
    if (v.type == json::Value::Bool) return v.b ? "true" : "false";
    return "";
}

} // namespace

std::string toText(const Report& r) {
    std::string o;
    line(o, "TrophyScout feasibility report (" + std::string(kReportSchema) + " v" + std::to_string(kReportSchemaVersion) + ")");
    line(o, "Game: " + r.game.text("title_id") + "  " + r.game.text("title") +
                (r.game.text("version").empty() ? "" : "  v" + r.game.text("version")));
    if (!r.game.text("build_id").empty()) line(o, "Build: " + r.game.text("build_id"));
    if (const json::Value* by = r.game.get("identified_by")) {
        for (const auto& x : by->items) line(o, "  identified by " + x.text("signal") + ": " + x.text("value") + " (" + x.text("source") + ")");
    }
    std::string engines;
    if (const json::Value* n = r.engine.get("names")) {
        for (const auto& x : n->items) engines += (engines.empty() ? "" : ", ") + x.s;
    }
    line(o, "Engine: " + (engines.empty() ? std::string("not detected") : engines) + " (confidence " +
                r.engine.text("confidence") + ")");

    line(o, "");
    line(o, "Stages:");
    for (const auto& s : r.stages) line(o, "  [" + std::string(stageStateName(s.state)) + "] " + s.name + ": " + s.reason);

    if (!r.errors.empty() || !r.warnings.empty() || !r.missing_prerequisites.empty()) {
        line(o, "");
        for (const auto& e : r.errors) line(o, "ERROR " + e);
        for (const auto& e : r.warnings) line(o, "warning: " + e);
        for (const auto& e : r.missing_prerequisites) line(o, "missing: " + e);
    }

    line(o, "");
    if (const json::Value* m = r.external_lists.get("sources")) {
        line(o, "External lists: " + std::to_string(m->items.size()));
        for (const auto& x : m->items) {
            std::string sig;
            if (const json::Value* s = x.get("signals")) {
                for (const auto& y : s->items) sig += (sig.empty() ? "" : ", ") + y.s;
            }
            line(o, "  [" + x.text("status") + "] " + x.text("source") + " (" + x.text("provider") + "; " + sig + ")" +
                        (x.text("why").empty() ? "" : ": " + x.text("why")));
        }
    }

    line(o, "");
    line(o, "Achievement candidates: " + std::to_string(r.candidates.size()));
    for (const auto& c : r.candidates) {
        std::string st;
        for (Status s : c.statuses) st += (st.empty() ? "" : ", ") + std::string(statusName(s));
        line(o, "  " + (c.id.empty() ? c.name : c.id + (c.name.empty() ? "" : " \"" + c.name + "\"")) + ": " + st);
        for (const auto& e : c.evidence) line(o, "      " + std::string(basisName(e.basis)) + ": " + e.what + " @ " + e.ref);
    }

    line(o, "");
    line(o, "Hooks: " + std::to_string(r.hooks.items.size()));
    for (const auto& h : r.hooks.items) {
        line(o, "  " + h.text("finder") + ": " + (h.get("ok") && h.get("ok")->b ? "candidate made" : "none") +
                    (h.text("why").empty() ? "" : " (" + h.text("why") + ")"));
        if (const json::Value* t = h.get("targets")) {
            for (const auto& x : t->items) line(o, "      target " + x.text("method") + " @ " + x.text("address") + " (" + x.text("register") + ")");
        }
        if (const json::Value* c = h.get("checks")) {
            for (const auto& x : c->items) line(o, "      check " + x.text("name") + ": " + text(*x.get("ok")) + " " + x.text("detail"));
        }
    }

    if (const json::Value* files = r.save_analysis.get("files")) {
        line(o, "");
        line(o, "Save analysis: " + r.save_analysis.text("summary"));
        for (const auto& f : files->items) {
            line(o, "  " + f.text("path") + " [" + f.text("format") + "]" + (f.text("limitation").empty() ? "" : ": " + f.text("limitation")));
            if (const json::Value* fl = f.get("fields")) {
                size_t n = 0;
                for (const auto& x : fl->items) {
                    if (++n > 25) {
                        line(o, "      ... " + std::to_string(fl->items.size() - 25) + " more in report.json");
                        break;
                    }
                    std::string vals;
                    if (const json::Value* v = x.get("values")) {
                        for (const auto& y : v->items) vals += (vals.empty() ? "" : " -> ") + text(y);
                    }
                    line(o, "      " + x.text("location") + " " + x.text("type") + " " + x.text("category") + ": " + vals +
                                (x.text("correlation").empty() ? "" : "  ~ " + x.text("correlation")));
                }
            }
        }
    }

    line(o, "");
    line(o, "Next steps:");
    int rank = 0;
    for (const auto& x : r.recommendations) {
        line(o, "  " + std::to_string(++rank) + ". [tier " + std::to_string(x.tier) + "] " + x.action);
        line(o, "     why: " + x.reason);
        for (const auto& e : x.evidence) line(o, "     evidence: " + e);
        for (const auto& e : x.missing) line(o, "     missing: " + e);
    }

    line(o, "");
    line(o, "Validation (tests performed):");
    if (r.validation.empty()) line(o, "  none recorded: nothing here is validated on PC or Switch");
    for (const auto& v : r.validation) line(o, "  " + v.kind + " " + v.achievement + " " + v.result + " " + v.date + ": " + v.procedure);
    for (const auto& c : r.checks) line(o, "  pipeline check " + c.name + ": " + (c.ok ? "ok" : "FAILED") + " " + c.detail);

    if (!r.outputs.members.empty()) {
        line(o, "");
        line(o, "Outputs:");
        for (const auto& m : r.outputs.members) line(o, "  " + m.first + ": " + text(m.second));
    }
    return o;
}

namespace {

bool need(const json::Value& o, const char* key, json::Value::Type t, const std::string& where, std::vector<std::string>& p) {
    const json::Value* v = o.get(key);
    if (!v) {
        p.push_back(where + ": missing \"" + key + "\"");
        return false;
    }
    if (v->type != t) {
        p.push_back(where + ": \"" + key + "\" has the wrong type");
        return false;
    }
    return true;
}

} // namespace

bool validate(const json::Value& r, std::vector<std::string>& p) {
    const size_t before = p.size();
    if (!r.isObject()) {
        p.push_back("report: not an object");
        return false;
    }
    if (r.text("schema") != kReportSchema) p.push_back("report: schema is not " + std::string(kReportSchema));
    need(r, "schema_version", json::Value::Number, "report", p);
    const char* objects[] = {"game", "engine", "resources", "external_lists", "save_analysis", "validation", "outputs"};
    for (const char* k : objects) need(r, k, json::Value::Object, "report", p);
    const char* arrays[] = {"findings", "achievements", "hooks", "stages", "errors", "warnings", "missing_prerequisites",
                            "recommendations"};
    for (const char* k : arrays) need(r, k, json::Value::Array, "report", p);
    if (p.size() != before) return false;

    const json::Value& g = *r.get("game");
    need(g, "title_id", json::Value::String, "game", p);
    need(g, "identified_by", json::Value::Array, "game", p);
    need(g, "inputs", json::Value::Object, "game", p);
    need(*r.get("engine"), "confidence", json::Value::String, "engine", p);

    // Validation records, by achievement, for the status rule below.
    std::vector<std::pair<std::string, std::string>> passed;   // (kind, achievement key)
    const json::Value& val = *r.get("validation");
    if (need(val, "tests", json::Value::Array, "validation", p)) {
        for (const auto& t : val.get("tests")->items) {
            const std::string kind = t.text("kind");
            if (kind != "pc" && kind != "switch") p.push_back("validation: test kind \"" + kind + "\" is not pc / switch");
            if (t.text("procedure").empty()) p.push_back("validation: a test without its procedure");
            if (t.text("result") == "pass") passed.emplace_back(kind, normKey(t.text("achievement")));
        }
    }
    need(val, "pipeline_checks", json::Value::Array, "validation", p);

    size_t i = 0;
    for (const auto& c : r.get("achievements")->items) {
        const std::string where = "achievements[" + std::to_string(i++) + "]";
        if (!need(c, "statuses", json::Value::Array, where, p) || !need(c, "evidence", json::Value::Array, where, p)) continue;
        if (c.get("statuses")->items.empty()) p.push_back(where + ": no status");
        bool generated = false;
        for (const auto& s : c.get("statuses")->items) {
            Status st;
            if (!statusFromName(s.s, st)) {
                p.push_back(where + ": unknown status \"" + s.s + "\"");
                continue;
            }
            generated = generated || st == Status::Generated;
            if (st == Status::ValidatedOnSwitch || st == Status::TestedOnPc) {
                const std::string kind = st == Status::ValidatedOnSwitch ? "switch" : "pc";
                const std::string k1 = normKey(c.text("id")), k2 = normKey(c.text("name"));
                bool ok = false;
                for (const auto& x : passed) ok = ok || (x.first == kind && (x.second == k1 || x.second == k2));
                if (!ok) p.push_back(where + ": " + s.s + " without a passing " + kind + " validation record");
                if (!generated) p.push_back(where + ": " + s.s + " without generated");
            }
        }
        for (const auto& e : c.get("evidence")->items) {
            if (!oneOf(e.text("basis"), kBasisNames, sizeof(kBasisNames) / sizeof(kBasisNames[0]))) {
                p.push_back(where + ": unknown evidence basis \"" + e.text("basis") + "\"");
            }
        }
    }
    i = 0;
    for (const auto& s : r.get("stages")->items) {
        const std::string where = "stages[" + std::to_string(i++) + "]";
        if (!oneOf(s.text("state"), kStageNames, 3)) p.push_back(where + ": unknown state \"" + s.text("state") + "\"");
        if (s.text("name").empty()) p.push_back(where + ": no name");
        if (s.text("state") != "completed" && s.text("reason").empty()) p.push_back(where + ": skipped or failed without a reason");
    }
    i = 0;
    for (const auto& x : r.get("recommendations")->items) {
        const std::string where = "recommendations[" + std::to_string(i++) + "]";
        if (x.text("action").empty() || x.text("reason").empty()) p.push_back(where + ": action and reason are required");
        const json::Value* e = x.get("evidence");
        const json::Value* m = x.get("missing");
        if (!e || !m || !e->isArray() || !m->isArray() || (e->items.empty() && m->items.empty())) {
            p.push_back(where + ": needs evidence or a missing prerequisite");
        }
    }
    i = 0;
    for (const auto& h : r.get("hooks")->items) {
        const std::string where = "hooks[" + std::to_string(i++) + "]";
        need(h, "finder", json::Value::String, where, p);
        need(h, "ok", json::Value::Bool, where, p);
        if (h.text("basis") == "validated") p.push_back(where + ": a hook is never validated by the pipeline");
    }
    return p.size() == before;
}

bool parseValidation(const std::string& text, std::vector<ValidationRecord>& out, std::string& why) {
    size_t pos = 0, n = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string l = trim(text.substr(pos, nl - pos));
        pos = nl + 1;
        ++n;
        if (l.empty() || l[0] == '#') continue;
        std::vector<std::string> f;
        size_t a = 0;
        while (true) {
            const size_t b = l.find('|', a);
            f.push_back(trim(l.substr(a, b == std::string::npos ? std::string::npos : b - a)));
            if (b == std::string::npos) break;
            a = b + 1;
        }
        if (f.size() < 5) {
            why = "line " + std::to_string(n) + ": expected kind | achievement | result | date | procedure";
            return false;
        }
        ValidationRecord v;
        v.kind = lower(f[0]);
        v.achievement = f[1];
        v.result = lower(f[2]);
        v.date = f[3];
        v.procedure = f[4];
        for (size_t k = 5; k < f.size(); ++k) v.procedure += " | " + f[k];
        if ((v.kind != "pc" && v.kind != "switch") || (v.result != "pass" && v.result != "fail") || v.procedure.empty()) {
            why = "line " + std::to_string(n) + ": kind must be pc / switch, result pass / fail, and the procedure given";
            return false;
        }
        out.push_back(v);
    }
    return true;
}

} // namespace scout
