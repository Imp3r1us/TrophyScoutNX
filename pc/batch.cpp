#include "batch.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>

namespace scout {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string nowUtc() {
    const std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    return b;
}

json::Value* member(json::Value& o, const std::string& k) {
    json::Value* v = o.get(k);
    return v ? v : &o.set(k, json::Value::object());
}

bool loadJson(const std::string& path, json::Value& out) {
    std::string text, why;
    return readFile(path, text) && json::parse(text, out, why) && out.isObject();
}

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }

size_t numberOf(const json::Value* v) { return v && v->type == json::Value::Number ? std::strtoull(v->s.c_str(), nullptr, 10) : 0; }

} // namespace

bool matchesFilter(const GameInput& g, const std::vector<std::string>& filters) {
    if (filters.empty()) return true;
    for (const auto& f : filters) {
        const std::string l = lower(f);
        if (lower(g.id).find(l) != std::string::npos || lower(g.title).find(l) != std::string::npos ||
            lower(g.folder).find(l) != std::string::npos) {
            return true;
        }
    }
    return false;
}

json::Value summarize(const std::vector<json::Value>& reports, const std::vector<std::string>& run_kind) {
    json::Value s = json::Value::object();
    s.set("schema", jstr("trophyscout.batch-summary"));
    s.set("schema_version", jnum(1));
    size_t n_now = 0, n_unchanged = 0, n_unsupported = 0, n_complete = 0, n_partial = 0, n_lists = 0, n_hooks = 0, n_saves = 0,
           n_manual = 0, n_drafts = 0, n_drafts_ok = 0, n_kept = 0, n_switch = 0, n_pc = 0;
    json::Value games = json::Value::array(), unsupported = json::Value::array();
    for (size_t i = 0; i < reports.size(); ++i) {
        const json::Value& r = reports[i];
        const json::Value* g = r.get("game");
        if (!g) continue;
        const std::string kind = i < run_kind.size() ? run_kind[i] : "analyzed";
        n_now += kind == "analyzed";
        n_unchanged += kind != "analyzed";
        std::vector<std::string> cats, failed;
        const bool eligible = g->get("eligible") && g->get("eligible")->b;
        if (const json::Value* st = r.get("stages")) {
            for (const auto& x : st->items) {
                if (x.text("state") == "failed") failed.push_back(x.text("name"));
            }
        }
        if (!eligible) {
            cats.push_back("unsupported");
            ++n_unsupported;
            json::Value u = json::Value::object();
            u.set("id", jstr(g->text("id")));
            u.set("reason", jstr(g->text("why_not")));
            unsupported.items.push_back(u);
        } else if (failed.empty()) {
            cats.push_back("complete");
            ++n_complete;
        } else {
            cats.push_back("partial");
            ++n_partial;
        }
        const json::Value* ext = r.get("external_lists");
        const bool list = ext && numberOf(ext->get("accepted")) > 0;
        bool hook = false;
        std::string finder;
        if (const json::Value* h = r.get("hooks")) {
            for (const auto& x : h->items) {
                finder = x.text("finder");
                hook = hook || (x.get("ok") && x.get("ok")->b);
            }
        }
        const json::Value* sa = r.get("save_analysis");
        const bool saves = sa && numberOf(sa->get("promising_fields")) > 0;
        bool tier5 = false;
        std::string next;
        if (const json::Value* rec = r.get("recommendations")) {
            for (const auto& x : rec->items) tier5 = tier5 || numberOf(x.get("tier")) == 5;
            if (!rec->items.empty()) next = rec->items[0].text("action");
        }
        const bool manual = eligible && (tier5 || (!hook && !saves));
        if (list) cats.push_back("external_list"), ++n_lists;
        if (hook) cats.push_back("candidate_hook"), ++n_hooks;
        if (saves) cats.push_back("save_evidence"), ++n_saves;
        if (manual) cats.push_back("manual_investigation"), ++n_manual;

        const json::Value* out = r.get("outputs");
        const std::string draft = out ? out->text("draft") : "";
        bool draft_ok = false;
        const json::Value* val = r.get("validation");
        if (val && val->get("pipeline_checks")) {
            for (const auto& c : val->get("pipeline_checks")->items) {
                if (c.text("name") == "draft schema") draft_ok = c.get("ok") && c.get("ok")->b;
            }
        }
        const std::string vstatus = val ? val->text("status") : "not_validated";
        n_drafts += !draft.empty();
        n_drafts_ok += !draft.empty() && draft_ok;
        n_kept += out && !out->text("draft_kept").empty();
        n_switch += vstatus == "some_validated_on_switch";
        n_pc += vstatus == "some_tested_on_pc";

        json::Value x = json::Value::object();
        x.set("id", jstr(g->text("id")));
        x.set("title", jstr(g->text("title")));
        std::string engines;
        if (const json::Value* e = r.get("engine")) {
            if (const json::Value* nm = e->get("names")) {
                for (const auto& y : nm->items) engines += (engines.empty() ? "" : ", ") + y.s;
            }
            x.set("engine_confidence", jstr(e->text("confidence")));
        }
        x.set("engine", jstr(engines));
        x.set("run", jstr(kind));
        x.set("categories", jstrs(cats));
        x.set("failed_stages", jstrs(failed));
        x.set("hook_finder", jstr(finder));
        x.set("draft", jstr(draft));
        x.set("draft_schema_ok", jbool(draft_ok));
        x.set("validation", jstr(vstatus));
        x.set("next_step", jstr(next));
        games.items.push_back(x);
    }
    json::Value c = json::Value::object();
    c.set("discovered", jnum(static_cast<long long>(reports.size())));
    c.set("analyzed_this_run", jnum(static_cast<long long>(n_now)));
    c.set("unchanged_or_done_earlier", jnum(static_cast<long long>(n_unchanged)));
    c.set("complete", jnum(static_cast<long long>(n_complete)));
    c.set("partial", jnum(static_cast<long long>(n_partial)));
    c.set("unsupported", jnum(static_cast<long long>(n_unsupported)));
    c.set("with_external_list", jnum(static_cast<long long>(n_lists)));
    c.set("with_candidate_hook", jnum(static_cast<long long>(n_hooks)));
    c.set("with_promising_save_fields", jnum(static_cast<long long>(n_saves)));
    c.set("needing_manual_investigation", jnum(static_cast<long long>(n_manual)));
    c.set("drafts_generated", jnum(static_cast<long long>(n_drafts)));
    c.set("drafts_schema_ok", jnum(static_cast<long long>(n_drafts_ok)));
    c.set("drafts_kept_reviewed", jnum(static_cast<long long>(n_kept)));
    c.set("games_with_switch_validation", jnum(static_cast<long long>(n_switch)));
    c.set("games_with_pc_tests_only", jnum(static_cast<long long>(n_pc)));
    s.set("counts", c);
    s.set("note", jstr("Categories overlap and are not comparable outcomes: a candidate hook is untested, a draft is not a "
                       "working list. Only validation records count as tests."));
    s.set("games", games);
    s.set("unsupported", unsupported);
    return s;
}

std::string summaryText(const json::Value& s) {
    std::string o = "TrophyScout batch summary\n";
    if (const json::Value* c = s.get("counts")) {
        for (const auto& m : c->members) o += "  " + m.first + ": " + m.second.s + "\n";
    }
    o += "  (" + s.text("note") + ")\n\n";
    if (const json::Value* g = s.get("games")) {
        for (const auto& x : g->items) {
            std::string cats;
            for (const auto& y : x.get("categories")->items) cats += (cats.empty() ? "" : ", ") + y.s;
            o += x.text("id") + "  " + x.text("title") + "  [" + (x.text("engine").empty() ? "no engine" : x.text("engine")) + "]  " +
                 x.text("run") + "\n    " + cats + "\n";
            if (!x.text("hook_finder").empty()) o += "    hook finder: " + x.text("hook_finder") + "\n";
            if (!x.text("draft").empty()) {
                o += "    draft: " + x.text("draft") + " (schema " + (x.get("draft_schema_ok")->b ? "ok" : "FAILED") + ", " +
                     x.text("validation") + ")\n";
            }
            if (!x.get("failed_stages")->items.empty()) {
                std::string f;
                for (const auto& y : x.get("failed_stages")->items) f += (f.empty() ? "" : ", ") + y.s;
                o += "    failed stages: " + f + "\n";
            }
            if (!x.text("next_step").empty()) o += "    next: " + x.text("next_step") + "\n";
        }
    }
    if (const json::Value* u = s.get("unsupported")) {
        if (!u->items.empty()) o += "\nUnsupported:\n";
        for (const auto& x : u->items) o += "  " + x.text("id") + ": " + x.text("reason") + "\n";
    }
    return o;
}

int runBatch(const BatchOptions& o) {
    DiscoverOptions d;
    d.input = o.input;
    d.events_dir = o.events_dir;
    d.saves_dir = o.saves_dir;
    d.validation_dir = o.validation_dir;
    std::vector<std::string> warnings;
    std::vector<GameInput> all = discover(d, warnings);
    for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (all.empty() && !warnings.empty()) return 2;

    std::vector<GameInput> games;
    for (const auto& g : all) {
        if (matchesFilter(g, o.filters)) games.push_back(g);
    }
    if (o.max_games && games.size() > o.max_games) games.resize(o.max_games);

    const std::string state_path = o.out + "/state.json";
    json::Value state = json::Value::object();
    loadJson(state_path, state);
    member(state, "games");
    // Looked up each time: adding members to state moves them (no pointer into it is kept across a change).
    const auto gstate = [&]() { return state.get("games"); };
    const std::string tool = toolVersion();

    // Resume: the interrupted batch's plan, minus what it finished; the game it stopped in skips that stage.
    std::vector<std::string> done;
    std::string crashed_game, crashed_stage;
    json::Value* batch = state.get("batch");
    const bool resuming = o.resume && batch && batch->text("status") == "running";
    if (o.resume && !resuming) std::fprintf(stderr, "nothing to resume in %s: starting a new batch\n", state_path.c_str());
    if (resuming) {
        std::vector<std::string> planned;
        if (const json::Value* p = batch->get("planned")) {
            for (const auto& x : p->items) planned.push_back(x.s);
        }
        if (const json::Value* p = batch->get("done")) {
            for (const auto& x : p->items) done.push_back(x.s);
        }
        if (const json::Value* cur = batch->get("current")) {
            crashed_game = cur->text("game");
            crashed_stage = cur->text("stage");
        }
        std::vector<GameInput> kept;
        for (const auto& id : planned) {
            for (const auto& g : games) {
                if (g.id == id) kept.push_back(g);
            }
        }
        games.swap(kept);
        std::fprintf(stderr, "resuming batch %s: %zu planned, %zu done%s%s\n", batch->text("id").c_str(), games.size(), done.size(),
                     crashed_game.empty() ? "" : ", stopped in ", crashed_game.empty() ? "" : (crashed_game + " / " + crashed_stage).c_str());
    }

    std::vector<std::string> lists;
    if (!o.lists_dir.empty()) {
        for (const auto& f : listFiles(o.lists_dir, false)) lists.push_back(o.lists_dir + "/" + f);
    }

    if (o.dry_run) {
        std::printf("dry run: %zu game(s) of %zu discovered, nothing is written\n", games.size(), all.size());
        for (const auto& g : games) {
            const std::string fp = fingerprint(g, lists, tool);
            const json::Value* prev = gstate()->get(g.id);
            const bool unchanged = !o.force && prev && prev->text("fingerprint") == fp && fileExists(o.out + "/games/" + g.id + "/report.json");
            std::printf("%s  %s  [%s]\n", g.id.c_str(), g.title.empty() ? "(no title)" : g.title.c_str(), g.main_format.c_str());
            for (const auto& s : g.identified_by) std::printf("    identified by %s: %s\n", s.signal.c_str(), s.value.c_str());
            if (!g.eligible) std::printf("    unsupported: %s (a report saying so would be written)\n", g.why_not.c_str());
            else if (has(done, g.id)) std::printf("    done earlier in this batch: skipped\n");
            else if (unchanged) std::printf("    inputs and tool unchanged: skipped (--force re-runs it)\n");
            else std::printf("    would run: %zu stages (each skipped when its prerequisite is absent)\n", registry().size());
            std::printf("    inputs: main %s%s%s%s%s%s\n", g.main_path.empty() ? "-" : g.main_path.c_str(),
                        g.metadata_path.empty() ? "" : ", metadata", g.metadata_mem_path.empty() ? "" : ", metadata memory copy",
                        g.romfs_dir.empty() ? "" : ", romfs/", g.saves_dir.empty() ? "" : ", saves", g.events_path.empty() ? "" : ", events");
            const std::string draft = o.out + "/drafts/" + g.id + ".json";
            std::string existing;
            if (readFile(draft, existing)) {
                const bool reviewed = existing.find("\"_reviewed\"") != std::string::npos;
                const std::string last = prev ? prev->text("draft_hash") : "";
                const bool edited = last != std::to_string(static_cast<unsigned long long>(fnv1a64(existing)));
                std::printf("    draft %s exists%s\n", draft.c_str(),
                            reviewed || edited ? (o.overwrite_reviewed ? ": reviewed/edited, would be REPLACED (--overwrite-reviewed)"
                                                                       : ": reviewed/edited, kept (new draft as .json.new)")
                                               : ": would be updated");
            }
        }
        return 0;
    }

    if (!resuming) {
        json::Value b = json::Value::object();
        b.set("id", jstr(nowUtc()));
        b.set("status", jstr("running"));
        std::vector<std::string> planned;
        for (const auto& g : games) planned.push_back(g.id);
        b.set("planned", jstrs(planned));
        b.set("done", json::Value::array());
        state.set("batch", b);
    }
    state.set("tool_version", jstr(tool));
    writeFile(state_path, json::write(state));

    std::vector<json::Value> reports;
    std::vector<std::string> kinds;
    size_t i = 0;
    for (const auto& g : games) {
        ++i;
        const std::string game_out = o.out + "/games/" + g.id;
        const std::string report_path = game_out + "/report.json";
        json::Value previous;
        const bool have_report = loadJson(report_path, previous);
        if (has(done, g.id) && have_report) {
            reports.push_back(previous);
            kinds.push_back("done earlier in this batch");
            continue;
        }
        const std::string fp = fingerprint(g, lists, tool);
        const json::Value* found = gstate()->get(g.id);
        const json::Value prev_copy = found ? *found : json::Value();
        const json::Value* prev = found ? &prev_copy : nullptr;
        if (!o.force && prev && prev->text("fingerprint") == fp && have_report && g.id != crashed_game) {
            std::printf("[%zu/%zu] %s: unchanged, skipped\n", i, games.size(), g.id.c_str());
            reports.push_back(previous);
            kinds.push_back("unchanged");
            state.get("batch")->get("done")->items.push_back(jstr(g.id));
            writeFile(state_path, json::write(state));
            continue;
        }
        std::printf("[%zu/%zu] %s %s\n", i, games.size(), g.id.c_str(), g.title.c_str());
        std::fflush(stdout);
        Report r;
        Context c(g, o, r);
        c.game_out = game_out;
        c.prev_draft_hash = prev ? prev->text("draft_hash") : "";
        if (!o.force && g.id == crashed_game) c.crashed_stage = crashed_stage;
        c.on_stage = [&](const std::string& stage) {
            json::Value cur = json::Value::object();
            cur.set("game", jstr(g.id));
            cur.set("stage", jstr(stage));
            state.get("batch")->set("current", cur);
            writeFile(state_path, json::write(state));
        };
        if (o.verbose) c.log = [](const std::string& l) { std::printf("%s\n", l.c_str()); };
        runGame(c);

        json::Value out = toJson(r);
        std::vector<std::string> problems;
        if (!validate(out, problems)) {   // a bug in a stage: say so in the report itself
            for (const auto& p : problems) r.errors.push_back("report format: " + p);
            out = toJson(r);
        }
        writeFile(report_path, json::write(out));
        if (o.text) writeFile(game_out + "/report.txt", toText(r));
        json::Value gs = json::Value::object();
        gs.set("fingerprint", jstr(fp));
        gs.set("draft_hash", jstr(c.draft_hash.empty() && prev ? prev->text("draft_hash") : c.draft_hash));
        gs.set("report", jstr(report_path));
        gs.set("last_run", jstr(nowUtc()));
        gstate()->set(g.id, gs);
        state.get("batch")->erase("current");
        state.get("batch")->get("done")->items.push_back(jstr(g.id));
        writeFile(state_path, json::write(state));

        size_t failed = 0;
        for (const auto& s : r.stages) failed += s.state == StageState::Failed;
        std::printf("    %s; %zu candidate(s), %zu failed stage(s), next: %s\n", g.eligible ? "analyzed" : ("unsupported: " + g.why_not).c_str(),
                    r.candidates.size(), failed, r.recommendations.empty() ? "-" : r.recommendations[0].action.c_str());
        reports.push_back(out);
        kinds.push_back("analyzed");
    }
    state.get("batch")->set("status", jstr("done"));
    state.get("batch")->set("finished", jstr(nowUtc()));
    writeFile(state_path, json::write(state));

    json::Value sum = summarize(reports, kinds);
    sum.set("batch", jstr(state.get("batch")->text("id")));
    sum.set("tool_version", jstr(tool));
    sum.set("input", jstr(o.input));
    sum.set("out", jstr(o.out));
    const std::string text = summaryText(sum);
    if (o.json) writeFile(o.out + "/summary.json", json::write(sum));
    if (o.text) writeFile(o.out + "/summary.txt", text);
    std::printf("\n%s", text.c_str());
    return 0;
}

} // namespace scout
