#include "stages.h"

#include "discovery.h"
#include "engines.h"
#include "il2cpp.h"
#include "json.h"
#include "reflist.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <system_error>

namespace scout {

namespace {

std::string hex(u64 v) {
    char t[24];
    std::snprintf(t, sizeof(t), "0x%llX", static_cast<unsigned long long>(v));
    return t;
}

void mkdirs(const std::string& d) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(d), ec);
}

std::string jlist(const std::vector<std::string>& v, size_t max = 5) {
    std::string o;
    for (size_t i = 0; i < v.size() && i < max; ++i) o += (i ? ", " : "") + v[i];
    if (v.size() > max) o += ", ... (" + std::to_string(v.size()) + ")";
    return o;
}

std::string hashText(const std::string& s) { return std::to_string(static_cast<unsigned long long>(fnv1a64(s))); }

// The game's achievement ids: the PC list's first, then ids found in the game (main.cpp's order).
std::vector<std::string> knownIds(const Context& c) {
    std::vector<std::string> ids;
    for (const auto& x : c.a.reference) {
        if (!x.id.empty()) ids.push_back(x.id);
    }
    for (const auto& x : c.a.achievement_ids) ids.push_back(x.text);
    return ids;
}

// ---- main -------------------------------------------------------------------------------------------------------

std::string preMain(const Context& c) { return c.g.eligible ? "" : "missing: " + c.g.why_not; }

bool runMain(Context& c, std::string& res) {
    mkdirs(c.game_out + "/work");
    const std::string bin = c.game_out + "/work/main.bin";
    c.layout = nso::parseAndDecompressNso(c.g.main_path, bin);
    if (!c.layout.success) {
        std::remove(bin.c_str());
        res = "NSO: " + c.layout.error;
        return false;
    }
    c.a = analyzer::analyze(bin, c.layout);
    std::remove(bin.c_str());
    if (!c.a.success) {
        res = "analyzer: " + c.a.error;
        return false;
    }
    analyzer::guessReader(c.a);
    c.main_ok = true;
    res = std::to_string(c.a.achievement_ids.size()) + " ids, " + std::to_string(c.a.achievement_strings.size()) +
          " texts, " + std::to_string(c.a.symbols.size()) + " symbols, engines: " +
          (c.a.engines.empty() ? std::string("none") : jlist(c.a.engines));
    return true;
}

// ---- romfs ------------------------------------------------------------------------------------------------------

std::string preRomfs(const Context& c) {
    return c.g.romfs_dir.empty() ? "missing: an extracted RomFS folder (romfs/) for the game's own files" : "";
}

bool runRomfs(Context& c, std::string& res) {
    const GameFiles gf = folderGameFiles(c.g.romfs_dir);
    if (gf.files.empty()) {
        res = "romfs/ holds no files";
        return false;
    }
    mkdirs(c.game_out + "/work");
    const size_t ids = c.a.achievement_ids.size();
    engines::scanGameFiles(gf, c.a, nullptr, c.game_out + "/work");
    analyzer::guessReader(c.a);
    res = std::to_string(gf.files.size()) + " files, " + std::to_string(c.a.achievement_ids.size() - ids) + " new ids";
    return true;
}

// ---- Unity il2cpp ------------------------------------------------------------------------------------------------

std::string metadataSource(const Context& c, std::string& label, std::string& stale) {
    stale.clear();
    if (!c.g.metadata_mem_path.empty()) {
        if (!c.g.build_id.empty() && c.g.metadata_mem_build == c.g.build_id) {
            label = "memory copy (its .mem.build marker is main's build)";
            return c.g.metadata_mem_path;
        }
        stale = "global-metadata.mem.dat is from " +
                (c.g.metadata_mem_build.empty() ? std::string("an unknown build (no marker)") : "build " + c.g.metadata_mem_build.substr(0, 16)) +
                ", main is " + c.g.build_id.substr(0, 16) + ": not used (copy it again with - in the running game)";
    }
    if (!c.g.metadata_path.empty()) {
        label = "global-metadata.dat in the game folder";
        return c.g.metadata_path;
    }
    const std::string dump = c.game_out + "/work/global-metadata.dat";
    if (fileExists(dump)) {
        label = "romfs/ (extracted; may be the base game's)";
        return dump;
    }
    return "";
}

std::string preUnity(const Context& c) {
    std::string label, stale;
    const std::string src = metadataSource(c, label, stale);
    if (!c.engine("Unity (il2cpp)") && src.empty()) return "n/a: not a Unity il2cpp game (no engine marker, no metadata)";
    if (src.empty()) {
        return "missing: global-metadata.dat (game folder, romfs/, or global-metadata.mem.dat + .mem.build for build " +
               c.g.build_id.substr(0, 16) + ")" + (stale.empty() ? "" : "; " + stale);
    }
    return "";
}

bool runUnity(Context& c, std::string& res) {
    std::string label, stale;
    const std::string src = metadataSource(c, label, stale);
    if (!stale.empty()) c.r.warnings.push_back(stale);
    std::string bytes;
    if (!readFile(src, bytes, 512u << 20)) {
        res = "can't read " + src;
        return false;
    }
    c.metadata.assign(bytes.begin(), bytes.end());
    c.metadata_from = label;
    il2cpp::Metadata md;
    std::string why;
    const bool loaded = md.load(c.metadata, why);
    json::Value m = json::Value::object();
    m.set("path", jstr(src));
    m.set("source", jstr(label));
    m.set("loaded", jbool(loaded));
    m.set("why", jstr(why));
    if (loaded) {
        m.set("version", jnum(md.version()));
        m.set("types", jnum(static_cast<long long>(md.typeCount())));
        m.set("methods", jnum(static_cast<long long>(md.methodCount())));
        m.set("images", jnum(static_cast<long long>(md.imageCount())));
    }
    if (!c.r.resources.get("metadata")) c.r.resources.set("metadata", json::Value::array());
    c.r.resources.get("metadata")->items.push_back(m);
    if (!loaded) {
        res = "global-metadata.dat didn't load: " + why;
        return false;
    }
    // The selected file's enums replace those read from romfs/ (possibly the base game's).
    if (label.compare(0, 6, "romfs/") != 0) {
        auto& e = c.a.achievement_enums;
        e.erase(std::remove_if(e.begin(), e.end(), [](const AchievementEnum& x) { return x.where.compare(0, 6, "romfs:") == 0; }), e.end());
        std::string ewhy;
        const size_t kept = engines::addAchievementEnums(engines::il2cppEnums(c.metadata, ewhy), "global-metadata.dat (" + label + ")", c.a);
        res = "v" + std::to_string(md.version()) + ", " + std::to_string(md.methodCount()) + " methods, " + std::to_string(kept) +
              " achievement enum(s), from the " + label;
    } else {
        res = "v" + std::to_string(md.version()) + ", " + std::to_string(md.methodCount()) + " methods, enums read by the romfs stage";
    }
    return true;
}

// ---- Unreal ------------------------------------------------------------------------------------------------------

std::string preUnreal(const Context& c) {
    if (!c.main_ok) return "n/a: main was not analyzed";
    return c.engine("Unreal Engine") ? "" : "n/a: not an Unreal Engine game";
}

bool runUnreal(Context& c, std::string& res) {
    std::string why;
    std::vector<engines::Il2cppEnum> ue;
    for (const auto& e : hook::unrealAchievementEnums(c.g.main_path, why)) {
        engines::Il2cppEnum x;
        x.name = e.name;
        for (const auto& m : e.members) x.members.push_back(EnumMember{m.name, m.value});
        ue.push_back(x);
    }
    const size_t kept = engines::addAchievementEnums(ue, "main (Unreal reflection data)", c.a);
    res = std::to_string(kept) + " achievement enum(s) in the reflection data" + (why.empty() ? "" : " (" + why + ")");
    return true;
}

// ---- reference lists ---------------------------------------------------------------------------------------------

std::string preLists(const Context&) { return ""; }

bool runLists(Context& c, std::string& res) {
    GameFolderProvider folder;
    ListsDirProvider dir(c.o.lists_dir);
    std::vector<const ListProvider*> providers = {&folder};
    if (!c.o.lists_dir.empty()) providers.push_back(&dir);
    std::vector<std::string> found;
    for (const auto& e : c.a.achievement_enums) {
        for (const auto& m : e.members) found.push_back(m.name);
    }
    for (const auto& s : c.a.achievement_ids) found.push_back(s.text);
    c.lists = resolveLists(c.g, providers, found, c.game_out + "/cache/lists");

    size_t accepted = 0, matched = 0;
    json::Value srcs = json::Value::array();
    for (const auto& s : c.lists.sources) {
        accepted += s.status == "accepted";
        json::Value x = json::Value::object();
        x.set("provider", jstr(s.provider));
        x.set("path", jstr(s.path));
        x.set("source", jstr(s.list.source));
        x.set("url", jstr(s.url));
        x.set("retrieved", jstr(s.retrieved));
        x.set("tid", jstr(s.tid));
        x.set("title", jstr(s.title));
        x.set("appid", jstr(s.appid));
        x.set("entries", jnum(static_cast<long long>(s.list.entries.size())));
        x.set("signals", jstrs(s.signals));
        x.set("id_overlap", jnum(static_cast<long long>(s.id_overlap)));
        x.set("status", jstr(s.status));
        x.set("why", jstr(s.why));
        srcs.items.push_back(x);
        if (s.status == "ambiguous") c.r.warnings.push_back("ambiguous external list " + s.path + ": " + s.why);
    }
    if (!c.lists.combined.entries.empty()) {
        // Reverse search: the strings of main and romfs/ read again, each searched for the list's ids / names /
        // descriptions (the list is only known now, after main named the game's ids).
        reflist::Finder finder(c.lists.combined);
        auto observe = [&finder](const std::string& s, const std::string& where, u64 off) { finder.onString(s, where, off); };
        const std::string bin = c.game_out + "/work/main.reverse.bin";
        const NsoDecompressResult layout = nso::parseAndDecompressNso(c.g.main_path, bin);
        if (layout.success) {
            Analysis again = analyzer::analyze(bin, layout, nullptr, observe);
            if (!c.g.romfs_dir.empty()) {
                const GameFiles gf = folderGameFiles(c.g.romfs_dir);
                if (!gf.files.empty()) engines::scanGameFiles(gf, again, nullptr, "");
            }
        }
        std::remove(bin.c_str());
        matched = reflist::apply(c.lists.combined, c.a, layout.success ? &finder : nullptr);
        json::Value rs = json::Value::object();
        rs.set("strings_read", jnum(static_cast<long long>(finder.strings())));
        rs.set("entries_seen", jnum(static_cast<long long>(finder.entriesSeen())));
        json::Value per = json::Value::array();
        for (const auto& r : c.a.reference) {
            json::Value x = json::Value::object();
            x.set("id", jstr(r.id));
            x.set("name", jstr(r.name));
            x.set("matched", jstr(r.found));
            x.set("how", jstr(r.how));
            x.set("game_key", jstr(r.key));
            x.set("seen", jnum(static_cast<long long>(r.seen_count)));
            json::Value where = json::Value::array();
            for (const auto& y : r.seen) {
                json::Value z = json::Value::object();
                z.set("kind", jstr(y.kind));
                z.set("where", jstr(y.where));
                z.set("offset", jnum(static_cast<long long>(y.offset)));
                z.set("text", jstr(y.text));
                z.set("beside", jstr(y.beside));
                where.items.push_back(z);
            }
            x.set("sightings", where);
            per.items.push_back(x);
        }
        rs.set("entries", per);
        c.r.external_lists.set("reverse_search", rs);
    }
    json::Value defs = json::Value::array();
    for (const auto& m : c.lists.merged) {
        json::Value x = json::Value::object();
        x.set("id", jstr(m.entry.id));
        x.set("name", jstr(m.entry.name));
        x.set("desc", jstr(m.entry.desc));
        x.set("hidden", jbool(m.entry.hidden));
        x.set("normalized", jstr(normKey(m.entry.id.empty() ? m.entry.name : m.entry.id)));
        x.set("sources", jstrs(m.sources));
        defs.items.push_back(x);
    }
    c.r.external_lists.set("sources", srcs);
    c.r.external_lists.set("accepted", jnum(static_cast<long long>(accepted)));
    c.r.external_lists.set("definitions", defs);
    c.r.external_lists.set("matched_in_game", jnum(static_cast<long long>(matched)));
    c.r.external_lists.set("note", jstr("External ids are matched to strings found in the Switch code; a match is not proof that "
                                        "the Switch build uses that id for that achievement."));
    if (c.lists.sources.empty()) {
        res = "no external list for this game";
    } else {
        res = std::to_string(c.lists.sources.size()) + " considered, " + std::to_string(accepted) + " accepted, " +
              std::to_string(c.lists.merged.size()) + " definitions, " + std::to_string(matched) + " matched in the game";
    }
    return true;
}

// ---- GameMaker events ------------------------------------------------------------------------------------------

std::string preGameMaker(const Context& c) { return c.engine("GameMaker") ? "" : "n/a: not a GameMaker game"; }

bool runGameMaker(Context& c, std::string& res) {
    std::string text;
    if (c.g.events_path.empty() || !readFile(c.g.events_path, text, 1 << 20)) {
        c.record = false;   // no file: the achievement script by name, else the recording hook (hook stage)
        res = "no events file: the hook stage looks for the game's achievement script, else makes a recording hook";
        return true;
    }
    size_t b = 0;
    while (b < text.size()) {   // main.cpp: a first line "record" asks for the recording hook
        size_t e = text.find('\n', b);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(b, e - b);
        b = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        c.record = line == "record";
        break;
    }
    if (c.record) {
        res = "events file asks for the recording hook";
        return true;
    }
    std::string why;
    if (!hook::parseEvents(text, c.events, why)) {
        res = "events file " + c.g.events_path + ": " + why;
        return false;
    }
    res = std::to_string(c.events.size()) + " event line(s) from " + c.g.events_path;
    return true;
}

// ---- hook --------------------------------------------------------------------------------------------------------

std::string preHook(const Context& c) {
    if (!c.o.hooks) return "n/a: --no-hooks";
    return c.main_ok ? "" : "n/a: main was not analyzed";
}

void nameHook(Context& c, bool by_event_line) {
    for (auto& ach : c.hook.achievements) {
        if (by_event_line) {   // the line's id, without probe_ and a _2.. suffix (main.cpp)
            std::string id = ach.name;
            if (id.rfind("probe_", 0) == 0) id = id.substr(6);
            for (int pass = 0; pass < 2; ++pass) {
                for (const auto& x : c.a.reference) {
                    if (x.id == id && ach.display.empty()) {
                        ach.display = x.name;
                        ach.desc = x.desc;
                        ach.hidden = x.hidden;
                    }
                }
                const size_t us = id.rfind('_');
                if (us == std::string::npos || us + 1 >= id.size() || id.find_first_not_of("0123456789", us + 1) != std::string::npos) break;
                id = id.substr(0, us);
            }
            continue;
        }
        const RefAchievement* r = nullptr;
        for (const auto& x : c.a.reference) {
            if (c.hook.by_name && x.id == ach.name) r = &x;
        }
        if (!r) r = analyzer::referenceFor(c.a, ach.name);
        if (r) {
            ach.display = r->name;
            ach.desc = r->desc;
            ach.hidden = r->hidden;
        }
    }
    if (!by_event_line && !c.hook.by_name && !c.a.reference.empty()) {   // numbered lists, in the enum's order
        std::vector<std::string> ref_ids;
        for (const auto& x : c.a.reference) ref_ids.push_back(x.id);
        std::vector<long long> values;
        size_t named = 0;
        for (const auto& ach : c.hook.achievements) {
            values.push_back(ach.value);
            named += !ach.display.empty();
        }
        const std::vector<int> num = reflist::byNumber(ref_ids, values);
        for (size_t k = 0; named * 2 < values.size() && k < num.size(); ++k) {
            if (num[k] < 0) continue;
            const RefAchievement& x = c.a.reference[static_cast<size_t>(num[k])];
            c.hook.achievements[k].display = x.name;
            c.hook.achievements[k].desc = x.desc;
            c.hook.achievements[k].hidden = x.hidden;
        }
    }
    if (!c.a.reference.empty() && !c.hook.achievements.empty()) {
        size_t named = 0;
        for (const auto& a : c.hook.achievements) named += !a.display.empty();
        hook::addCheck(c.hook, "PC list", named > 0,
                       "matched " + std::to_string(named) + "/" + std::to_string(c.a.reference.size()) + " PC / PS4 ids (" +
                           std::to_string(c.hook.achievements.size()) + " hooked)");
    }
}

bool runHook(Context& c, std::string& res) {
    const bool unity = c.engine("Unity (il2cpp)"), unreal = c.engine("Unreal Engine"), gm = c.engine("GameMaker");
    const std::vector<std::string> ids = knownIds(c);
    std::string finder;
    // The console app's choice (source/main.cpp), in the same order.
    if (gm && c.record) {
        finder = "gamemaker-record";
        c.hook = hook::makeRecord(c.g.main_path);
    } else if (gm && !c.events.empty()) {
        finder = "gamemaker-events";
        c.hook = hook::makeEvents(c.g.main_path, c.events);
    } else if (gm) {
        finder = "gamemaker-script";
        c.hook = hook::makeGameMaker(c.g.main_path, ids);
    } else if (!c.metadata.empty() || unreal) {
        finder = c.metadata.empty() ? "unreal" : "unity-il2cpp";
        c.hook = hook::make(c.g.main_path, c.metadata, ids);
    } else {
        finder = "native";
        if (unity) c.r.warnings.push_back("Unity il2cpp game without metadata: only the any-engine finder ran");
        c.hook = hook::makeNative(c.g.main_path, ids);
    }
    c.hook_tried = true;
    nameHook(c, finder == "gamemaker-events" || finder == "gamemaker-record");
    hook::summarize(c.hook);
    hook::verify(c.g.main_path, c.hook);   // a patch that fails its structural check is never packaged

    json::Value h = json::Value::object();
    h.set("finder", jstr(finder));
    h.set("ok", jbool(c.hook.ok));
    h.set("why", jstr(c.hook.why));
    h.set("basis", jstr("heuristic"));
    h.set("enum", jstr(c.hook.enum_name));
    h.set("by_name", jbool(c.hook.by_name));
    h.set("record", jbool(c.hook.record));
    h.set("build", jstr(c.hook.build_id_full));
    h.set("achievements", jnum(static_cast<long long>(c.hook.achievements.size())));
    if (!c.metadata_from.empty()) h.set("metadata_from", jstr(c.metadata_from));
    json::Value checks = json::Value::array();
    for (const auto& k : c.hook.checks) {
        json::Value x = json::Value::object();
        x.set("name", jstr(k.name));
        x.set("ok", jbool(k.ok));
        x.set("detail", jstr(k.detail));
        checks.items.push_back(x);
    }
    h.set("checks", checks);
    json::Value targets = json::Value::array();
    for (size_t i = 0; i < c.hook.hooks.size(); ++i) {
        if (c.hook.record && i >= 20) break;   // recording hooks have thousands
        const auto& t = c.hook.hooks[i];
        json::Value x = json::Value::object();
        x.set("method", jstr(t.method));
        x.set("address", jstr("main+" + hex(t.address)));
        x.set("register", jstr("w" + std::to_string(t.arg_register)));
        x.set("first_instruction", jstr(hex(t.first_instruction)));
        targets.items.push_back(x);
    }
    h.set("targets", targets);
    h.set("targets_total", jnum(static_cast<long long>(c.hook.hooks.size())));
    if (!c.o.retarget_dir.empty()) {   // an earlier build's hooks, found again in this main by their signatures
        const std::string tid = c.g.title_id.empty() ? c.g.id : c.g.title_id;
        std::string text, why;
        if (readFile(c.o.retarget_dir + "/" + tid + "/hook.txt", text) || readFile(c.o.retarget_dir + "/" + tid + ".txt", text)) {
            hook::Info old;
            std::vector<hook::Retarget> rt;
            json::Value a = json::Value::array();
            if (hook::parseInfo(text, old, why) && hook::retarget(c.g.main_path, old, rt, why)) {
                for (const auto& t : rt) {
                    json::Value x = json::Value::object();
                    x.set("old_address", jstr("main+" + hex(t.old_address)));
                    x.set("status", jstr(t.status));
                    x.set("matches", jnum(static_cast<long long>(t.matches)));
                    std::vector<std::string> found;
                    for (u64 f : t.found) found.push_back("main+" + hex(f));
                    x.set("found", jstrs(found));
                    x.set("engine", jstr(t.engine));
                    x.set("identity", jstr(t.identity));
                    a.items.push_back(x);
                    if (t.status != "same" && t.status != "moved") c.r.warnings.push_back("retarget: " + hook::retargetLine(t));
                }
            } else {
                c.r.warnings.push_back("retarget: " + why);
            }
            h.set("retarget", a);
        }
    }
    std::vector<std::string> log(c.hook.log.begin(), c.hook.log.begin() + std::min<size_t>(c.hook.log.size(), 200));
    h.set("log", jstrs(log));
    // Every function the finder looked at, with code facts and explained evidence (discovery.h).
    {
        std::vector<discovery::FunctionCandidate> fc = discovery::fromResult(c.hook);
        std::vector<u64> addrs;
        for (const auto& x : fc) {
            if (x.address) addrs.push_back(x.address);
        }
        std::vector<hook::CodeFacts> facts;
        std::string fwhy;
        if (!addrs.empty() && hook::codeFacts(c.g.main_path, addrs, facts, fwhy)) discovery::addFacts(fc, facts);
        size_t matched = 0;
        for (const auto& a : c.hook.achievements) {
            for (const auto& x : c.a.reference) matched += x.how == "id" && (x.found == a.name || x.id == a.name);
        }
        discovery::rank(fc, c.hook, matched);
        h.set("function_candidates", discovery::toJson(fc));
    }
    if (c.hook.ok) {
        const std::string pkg = c.game_out + "/hook";
        std::string why;
        const std::string tid = c.g.title_id.empty() ? c.g.id : c.g.title_id;
        if (hook::writeFiles(c.hook, pkg, tid, c.g.title.empty() ? tid : c.g.title, why)) {
            h.set("package", jstr(pkg));
            c.r.outputs.set("hook_package", jstr(pkg));
        } else {
            c.r.errors.push_back("hook package: " + why);
        }
    }
    c.r.hooks.items.push_back(h);
    res = finder + ": " + (c.hook.ok ? std::to_string(c.hook.hooks.size()) + " target(s), " +
                                           std::to_string(c.hook.achievements.size()) + " achievement(s) (candidate, untested)"
                                     : "no hook: " + c.hook.why);
    return true;
}

// ---- saves -------------------------------------------------------------------------------------------------------

std::string preSaves(const Context& c) {
    return c.g.saves_dir.empty() ? "missing: save snapshots (saves/<snapshot>/ in the game folder, or --saves <dir>/<id>/)" : "";
}

bool runSaves(Context& c, std::string& res) {
    c.saves = analyzeSaves(c.g.saves_dir, c.lists.combined.entries);
    c.saves_done = true;
    c.r.save_analysis = saveJson(c.saves);
    for (const auto& w : c.saves.warnings) c.r.warnings.push_back("saves: " + w);
    res = c.r.save_analysis.text("summary");
    return true;
}

// ---- candidates (normalized findings) ---------------------------------------------------------------------------

std::string preCandidates(const Context&) { return ""; }

void finding(Report& r, const char* kind, const std::string& text, const std::string& ref, Basis b) {
    json::Value x = json::Value::object();
    x.set("kind", jstr(kind));
    x.set("text", jstr(text));
    x.set("ref", jstr(ref));
    x.set("basis", jstr(basisName(b)));
    r.findings.items.push_back(x);
}

std::string where(const FoundString& s) {
    return "main " + s.segment + "+" + hex(s.file_offset) + (s.address ? " (address " + hex(s.address) + ")" : "");
}

void addOrWarn(Report& r, Candidate& c, Status s, const Evidence& e) {
    std::string why;
    if (!addStatus(c, s, e, why)) r.warnings.push_back((c.id.empty() ? c.name : c.id) + ": " + why);
}

bool runCandidates(Context& c, std::string& res) {
    Report& r = c.r;
    const Analysis& a = c.a;
    // Engine and its confidence: evidence from main, from the game's files, or a metadata file (docs/BATCH.md).
    json::Value names = json::Value::array(), ev = json::Value::array();
    size_t from_main = 0, from_files = 0;
    for (size_t i = 0; i < a.engines.size(); ++i) {
        names.items.push_back(jstr(a.engines[i]));
        const std::string e = i < a.engine_evidence.size() ? a.engine_evidence[i] : "";
        const bool file = !e.empty() && (e[0] == '/' || e.compare(0, 6, "romfs:") == 0);
        (file ? from_files : from_main)++;
        json::Value x = json::Value::object();
        x.set("engine", jstr(a.engines[i]));
        x.set("evidence", jstr(e));
        x.set("from", jstr(file ? "game files" : "main"));
        ev.items.push_back(x);
    }
    if (!c.metadata.empty()) ++from_files;   // a metadata file that loaded is Unity il2cpp's own
    r.engine.set("names", names);
    r.engine.set("evidence", ev);
    // high: main and the game's files agree; medium: one source; none: no marker (docs/BATCH.md).
    r.engine.set("confidence", jstr(a.engines.empty() ? "none" : from_main && from_files ? "high" : "medium"));
    if (a.engines.size() > 1) r.warnings.push_back("several engines detected: " + jlist(a.engines));
    r.engine.set("reader_guess", jstr(a.reader_guess));
    r.engine.set("reader_reason", jstr(a.reader_reason));

    // Resources.
    if (c.main_ok) {
        json::Value exe = json::Value::object();
        exe.set("path", jstr(c.g.main_path));
        exe.set("format", jstr(c.g.main_format));
        exe.set("build_id", jstr(c.layout.build_id_hex));
        exe.set("size", jnum(static_cast<long long>(c.layout.total_decompressed_size)));
        json::Value segs = json::Value::array();
        for (const auto& s : c.layout.segments) {
            json::Value x = json::Value::object();
            x.set("name", jstr(s.name));
            x.set("size", jnum(s.decompressed_size));
            x.set("compressed", jbool(s.compressed));
            segs.items.push_back(x);
        }
        exe.set("segments", segs);
        exe.set("bss_size", jnum(c.layout.bss_size));
        json::Value exes = json::Value::array();
        exes.items.push_back(exe);
        r.resources.set("executables", exes);
        json::Value sym = json::Value::object();
        sym.set("total", jnum(static_cast<long long>(a.symbols_total)));
        sym.set("imported", jnum(static_cast<long long>(a.symbols_imported)));
        sym.set("exported_functions", jnum(static_cast<long long>(a.functions_exported)));
        sym.set("stripped", jbool(a.functions_exported == 0));
        r.resources.set("symbols", sym);
        if (a.functions_exported == 0) r.warnings.push_back("main exports no functions (stripped): the symbol finder has nothing to read");
    } else {
        r.resources.set("executables", json::Value::array());
    }
    r.resources.set("game_files", jstrs(std::vector<std::string>(a.game_files.begin(), a.game_files.begin() + std::min<size_t>(a.game_files.size(), 100))));
    r.resources.set("game_files_notes", jstrs(a.game_files_notes));
    r.resources.set("features", jstrs(a.features));
    r.resources.set("engine_notes", jstrs(a.notes));

    // Findings: direct observations, capped (the counts stay exact).
    json::Value counts = json::Value::object();
    counts.set("achievement_ids", jnum(static_cast<long long>(a.achievement_ids.size())));
    counts.set("achievement_texts", jnum(static_cast<long long>(a.achievement_strings.size())));
    counts.set("achievement_enums", jnum(static_cast<long long>(a.achievement_enums.size())));
    counts.set("symbols", jnum(static_cast<long long>(a.symbols.size())));
    counts.set("save_hints", jnum(static_cast<long long>(a.save_hints.size())));
    r.resources.set("finding_counts", counts);
    for (const auto& e : a.achievement_enums) {
        finding(r, "enum", e.name + " (" + std::to_string(e.members.size()) + " members)", e.where, Basis::Observed);
    }
    size_t n = 0;
    for (const auto& s : a.symbols) {
        if (s.category == "achievement" && ++n <= 100) finding(r, "symbol", s.name, s.imported ? "import" : "main+" + hex(s.address), Basis::Observed);
    }
    n = 0;
    for (const auto& s : a.achievement_strings) {
        if (++n <= 100) finding(r, "achievement_text", s.text, where(s), Basis::Observed);
    }
    n = 0;
    for (const auto& s : a.save_hints) {
        if (++n <= 50) finding(r, "save_hint", s.text, where(s), Basis::Observed);
    }

    // Candidates. Internal identifiers first (enum members, then ids found as strings).
    for (const auto& e : a.achievement_enums) {
        for (const auto& m : e.members) {
            Candidate& cd = r.candidate(m.name);
            addOrWarn(r, cd, Status::InternalIdentifierFound,
                      {Basis::Observed, "enum member", e.where + ": " + e.name + "." + m.name + " = " + std::to_string(m.value)});
        }
    }
    for (const auto& s : a.achievement_ids) {
        Candidate& cd = r.candidate(s.text);
        addOrWarn(r, cd, Status::InternalIdentifierFound, {Basis::Observed, "id-like string", where(s)});
    }
    // External definitions, joined to what they matched.
    for (const auto& x : a.reference) {
        Candidate& cd = x.found.empty() ? r.candidate(x.id, x.name) : r.candidate(x.found, x.name);
        if (cd.name.empty() || !x.found.empty()) cd.name = x.name;
        if (cd.desc.empty()) cd.desc = x.desc;
        for (const auto& m : c.lists.merged) {
            if (m.entry.name == x.name && m.entry.id == x.id) {
                for (const auto& s : m.sources) {
                    if (std::find(cd.sources.begin(), cd.sources.end(), s) == cd.sources.end()) cd.sources.push_back(s);
                }
            }
        }
        addOrWarn(r, cd, Status::ExternalDefinitionFound,
                  {Basis::Observed, "external definition", (x.id.empty() ? "" : x.id + " ") + "\"" + x.name + "\" in " + a.reference_source});
        if (!x.found.empty()) {
            addOrWarn(r, cd, Status::InternalIdentifierFound,
                      {x.how == "id" ? Basis::Observed : Basis::Heuristic, "external entry matched a game id by " + x.how, x.found});
        }
    }
    // GameMaker events file lines: conditions chosen by hand.
    for (const auto& e : c.events) {
        if (e.id.rfind("probe_", 0) == 0) continue;
        Candidate& cd = r.candidate(e.id);
        addOrWarn(r, cd, Status::CandidateConditionFound, {Basis::Manual, "events file: runs when " + e.function, c.g.events_path});
    }
    // Hook: each achievement it would record (not for recording hooks: they count functions, not achievements).
    if (c.hook.ok && !c.hook.record) {
        std::string targets;
        for (const auto& t : c.hook.hooks) targets += (targets.empty() ? "" : ", ") + t.method + " @ main+" + hex(t.address);
        for (const auto& h : c.hook.achievements) {
            if (h.name.rfind("probe_", 0) == 0) continue;
            Candidate& cd = r.candidate(h.name, h.display);
            addOrWarn(r, cd, Status::CandidateHookFound,
                      {Basis::Heuristic,
                       c.hook.by_name ? "hook sets this name's bit (hash looked up)" : "hook sets bit " + std::to_string(h.value),
                       targets.substr(0, 300)});
        }
    }
    // Save fields tied to a definition by name or by the snapshot notes.
    for (const auto& f : c.saves.files) {
        for (const auto& fl : f.fields) {
            if (fl.correlated.empty()) continue;
            Candidate& cd = r.candidate(fl.correlated);
            addOrWarn(r, cd, Status::CandidateSaveFieldFound,
                      {Basis::Heuristic, fl.category + " " + fl.type + ": " + fl.correlation, f.path + " @ " + fl.location});
        }
    }
    res = std::to_string(r.candidates.size()) + " candidate(s)";
    return true;
}

// ---- draft -------------------------------------------------------------------------------------------------------

std::string preDraft(const Context& c) { return c.main_ok ? "" : "n/a: main was not analyzed (nothing to draft from)"; }

void checkList(Context& c, const std::string& name, const std::string& text) {
    std::vector<std::string> errors, warnings;
    const bool ok = checkTrophyList(text, errors, warnings);
    c.r.checks.push_back({name, ok, ok ? "valid (" + std::to_string(warnings.size()) + " warning(s))" : jlist(errors, 8)});
    size_t placeholders = 0;
    for (const auto& w : warnings) {
        if (w.find("placeholder rule") != std::string::npos) ++placeholders;
        else c.r.warnings.push_back(name + ": " + w);
    }
    if (placeholders) {
        c.r.warnings.push_back(name + ": " + std::to_string(placeholders) +
                               " placeholder rule(s) (path \"?\", external achievements not found in the game): fill in before use");
    }
}

bool runDraft(Context& c, std::string& res) {
    const std::string tid = c.g.title_id.empty() ? c.g.id : c.g.title_id;
    const std::string tmp = c.game_out + "/work/draft.json";
    std::string err, text;
    mkdirs(c.game_out + "/work");
    if (!analyzer::writeTrophyDraft(tmp, tid, c.g.title.empty() ? tid : c.g.title, c.a, err) || !readFile(tmp, text)) {
        res = err.empty() ? "can't read the draft back" : err;
        return false;
    }
    std::remove(tmp.c_str());
    checkList(c, "draft schema", text);

    // Never replace a hand-edited or reviewed draft silently: the new one goes beside it as .new.
    const std::string final_path = c.o.out + "/drafts/" + c.g.id + ".json";
    std::string existing;
    const bool exists = readFile(final_path, existing);
    const bool reviewed = exists && existing.find("\"_reviewed\"") != std::string::npos;
    const bool edited = exists && hashText(existing) != c.prev_draft_hash && hashText(existing) != hashText(text);
    std::string written = final_path;
    if (exists && (reviewed || edited) && !c.o.overwrite_reviewed) {
        written = final_path + ".new";
        c.r.warnings.push_back("kept " + final_path + " (" + (reviewed ? "marked _reviewed" : "edited since the last run") +
                               "): the new draft is " + written + " (--overwrite-reviewed replaces it)");
        c.r.outputs.set("draft_kept", jstr(final_path));
    }
    if (!(exists && written == final_path && existing == text) && !writeFile(written, text)) {
        res = "can't write " + written;
        return false;
    }
    c.draft_written = written;
    if (written == final_path) c.draft_hash = hashText(text);
    c.r.outputs.set("draft", jstr(written));

    // Generated status and provenance: each draft entry back to the evidence it came from.
    json::Value root;
    std::string why;
    json::Value prov = json::Value::object();
    prov.set("generator", jstr("analyzer::writeTrophyDraft (count rules on found ids: a guess until a save reader confirms them)"));
    prov.set("pipeline_version", jstr(kPipelineVersion));
    prov.set("draft", jstr(written));
    json::Value entries = json::Value::array();
    if (json::parse(text, root, why) && root.get("achievements")) {
        for (const auto& x : root.get("achievements")->items) {
            const json::Value* rule = x.get("rule");
            const std::string path = rule ? rule->text("path") : "";
            Candidate& cd = path.empty() || path == "?" ? c.r.candidate(x.text("_ref"), x.text("name")) : c.r.candidate(path, x.text("name"));
            json::Value p = json::Value::object();
            // An entry without a real rule (writeTrophyDraft's placeholder path "?" for an external achievement not
            // found in the game) is a slot to fill in, not a generated rule.
            p.set("placeholder", jbool(!rule || path == "?"));
            if (rule && path != "?") {
                const Evidence e{Basis::Generated, "draft rule " + rule->text("type") + " on \"" + path + "\"", written + ": " + x.text("id")};
                addOrWarn(c.r, cd, Status::Generated, e);
            }
            p.set("id", jstr(x.text("id")));
            p.set("rule_path", jstr(path));
            json::Value evs = json::Value::array();
            for (const auto& y : cd.evidence) evs.items.push_back(jevidence(y));
            p.set("evidence", evs);
            entries.items.push_back(p);
        }
    }
    prov.set("achievements", entries);
    const std::string prov_path = (written == final_path ? final_path.substr(0, final_path.size() - 5) : written) + ".provenance.json";
    writeFile(prov_path, json::write(prov));
    c.r.outputs.set("draft_provenance", jstr(prov_path));

    // The hook package's own TrophyNX list.
    size_t hooked = 0;
    if (c.hook.ok) {
        const std::string list = c.game_out + "/hook/switch/TrophyNX/games/" + tid + ".json";
        std::string ltext;
        if (readFile(list, ltext)) {
            checkList(c, "hook list schema", ltext);
            for (const auto& h : c.hook.achievements) {
                if (c.hook.record || h.name.rfind("probe_", 0) == 0) continue;
                Candidate& cd = c.r.candidate(h.name, h.display);
                addOrWarn(c.r, cd, Status::Generated, {Basis::Generated, "hook patch + memory rule", list});
                ++hooked;
            }
        }
    }
    // A reviewed list beside the outputs is checked, never written.
    const std::string rev = c.o.out + "/reviewed/" + c.g.id + ".json";
    std::string rtext;
    if (readFile(rev, rtext)) {
        checkList(c, "reviewed list schema", rtext);
        c.r.outputs.set("reviewed", jstr(rev));
    }
    res = "draft " + written + (hooked ? ", hook list for " + std::to_string(hooked) : "");
    return true;
}

// ---- validation records ----------------------------------------------------------------------------------------

std::string preValidation(const Context& c) {
    return c.g.validation_path.empty() ? "n/a: no validation.txt: nothing recorded as tested on PC or Switch" : "";
}

bool runValidation(Context& c, std::string& res) {
    std::string text, why;
    readFile(c.g.validation_path, text, 1 << 20);
    std::vector<ValidationRecord> recs;
    if (!parseValidation(text, recs, why)) {
        res = c.g.validation_path + ": " + why;
        return false;
    }
    size_t applied = 0;
    for (const auto& v : recs) {
        c.r.validation.push_back(v);
        if (v.result != "pass") continue;
        Candidate* cd = nullptr;
        for (auto& x : c.r.candidates) {
            if (normKey(x.id) == normKey(v.achievement) || (!x.name.empty() && normKey(x.name) == normKey(v.achievement))) cd = &x;
        }
        if (!cd) {
            c.r.warnings.push_back("validation record for unknown achievement \"" + v.achievement + "\"");
            continue;
        }
        const Evidence e{Basis::Validated, v.kind + " test " + v.date + ": " + v.procedure, c.g.validation_path};
        std::string w;
        if (addStatus(*cd, v.kind == "switch" ? Status::ValidatedOnSwitch : Status::TestedOnPc, e, w)) ++applied;
        else c.r.warnings.push_back("validation record for \"" + v.achievement + "\" not applied: " + w);
    }
    res = std::to_string(recs.size()) + " record(s), " + std::to_string(applied) + " applied";
    return true;
}

// ---- recommendations --------------------------------------------------------------------------------------------

std::string preRecommend(const Context&) { return ""; }

void rec(Report& r, int tier, const std::string& action, const std::string& reason, std::vector<std::string> ev,
         std::vector<std::string> missing = {}) {
    if (ev.empty() && missing.empty()) ev.push_back("(none)");
    r.recommendations.push_back({tier, action, reason, ev, missing});
}

bool runRecommend(Context& c, std::string& res) {
    Report& r = c.r;
    const Analysis& a = c.a;
    // Every candidate short of a Switch validation needs a review; an unanalyzable game's are unsupported.
    for (auto& cd : r.candidates) {
        if (!c.g.eligible) {
            addOrWarn(r, cd, Status::Unsupported, {Basis::Observed, "game not analyzable", c.g.why_not});
        } else if (!hasStatus(cd, Status::ValidatedOnSwitch)) {
            addOrWarn(r, cd, Status::ManualReviewRequired, {});
        }
    }
    if (!c.g.eligible) {
        rec(r, 2, "Provide main as an NSO", "the executable is what every analyzer reads", {}, {c.g.why_not});
    }
    if (c.g.eligible && !c.main_ok) {
        const StageRun* m = r.stage("main");
        rec(r, 2, "Copy main again (main_copy.nso from the console, or exefs/main of a dump): it didn't parse",
            "every analyzer reads main; a truncated or damaged copy stops them all", {m ? "main stage: " + m->reason : "main stage failed"},
            {"a readable main NSO"});
    }
    const bool unity = c.engine("Unity (il2cpp)"), gm = c.engine("GameMaker");
    // Tier 1: candidates waiting for a test.
    if (c.hook.ok && !c.hook.record) {
        std::vector<std::string> ev;
        for (const auto& t : c.hook.hooks) ev.push_back(t.method + " @ main+" + hex(t.address));
        rec(r, 1, "Install the hook package and check it in-game (- check), then record the result in validation.txt",
            "a hook is a candidate: it only works if the game calls that function when the achievement is earned", ev);
    } else if (c.hook.ok && c.hook.record) {
        rec(r, 1, "Install the recording hook and compare checks around one achievement (README: Recording)",
            "GameMaker game with no events file and no achievement script: the events that run at that moment are the conditions",
            {std::to_string(c.hook.hooks.size()) + " functions instrumented"});
    }
    if (c.saves.promising) {
        std::vector<std::string> ev;
        for (const auto& f : c.saves.files) {
            for (const auto& fl : f.fields) {
                if (!fl.noise && (fl.event_specific || !fl.correlation.empty())) ev.push_back(f.path + " @ " + fl.location + " (" + fl.category + ")");
            }
        }
        rec(r, 1, "Confirm the promising save fields with another snapshot pair (earn the achievement again, or on another save)",
            "a field that changed once next to an event may still be unrelated progression", std::vector<std::string>(ev.begin(), ev.begin() + std::min<size_t>(ev.size(), 6)));
    }
    // Tier 2: an applicable analyzer is missing its input.
    if (unity && c.metadata.empty()) {
        rec(r, 2, "Provide global-metadata.dat for this build (romfs/, or the memory copy: - in TrophyScout from the album)",
            "Unity il2cpp: the achievement enum and the unlock methods are only named in the metadata", {"engine marker: Unity (il2cpp)"},
            {"global-metadata.dat"});
    }
    for (const auto& k : c.hook.checks) {
        if (k.name == "metadata" && !k.ok) {
            rec(r, 2, "Copy global-metadata.dat from the running game's memory for this exact build (- check), then run again",
                "the metadata and main don't belong together: a hook from them would patch unrelated functions", {"check metadata: " + k.detail},
                {"global-metadata.mem.dat + .mem.build for build " + c.g.build_id.substr(0, 16)});
        }
    }
    for (const auto& f : c.saves.files) {
        if (f.format == "gzip" || f.format == "zlib" || f.format == "zstd" || f.format == "lz4" || f.format == "zip" ||
            f.format == "high_entropy") {
            rec(r, 2, "Provide a decompressed or documented export of save file " + f.path,
                "it can't be compared as values in its current form", {"format " + f.format}, {f.limitation});
        }
    }
    // Tier 3: concrete evidence to investigate.
    if (!c.hook.ok || c.hook.record) {
        std::vector<std::string> syms;
        for (const auto& s : a.symbols) {
            if (s.category == "achievement" && !s.imported) syms.push_back(s.name + " @ main+" + hex(s.address));
        }
        if (!syms.empty()) {
            rec(r, 3, "Investigate the candidate unlock functions (callers, parameters) in Ghidra",
                "main exports achievement functions but no hook was made from them" + (c.hook.why.empty() ? std::string() : ": " + c.hook.why),
                std::vector<std::string>(syms.begin(), syms.begin() + std::min<size_t>(syms.size(), 6)));
        }
        bool metadata_refused = false;
        for (const auto& k : c.hook.checks) metadata_refused = metadata_refused || (k.name == "metadata" && !k.ok);
        if (!a.achievement_enums.empty() && (unity || c.engine("Unreal Engine")) && !metadata_refused) {
            rec(r, 3, std::string("Analyze the ") + (unity ? "Unity IL2CPP metadata" : "Unreal reflection data") +
                          ": which methods take the achievement enum",
                "an achievement enum exists but no unlock method was hooked" + (c.hook.why.empty() ? std::string() : ": " + c.hook.why),
                {a.achievement_enums[0].name + " (" + std::to_string(a.achievement_enums[0].members.size()) + " members) in " + a.achievement_enums[0].where});
        }
        if (!a.achievement_ids.empty() || !a.achievement_strings.empty()) {
            std::vector<std::string> ev;
            for (size_t i = 0; i < a.achievement_ids.size() && ev.size() < 5; ++i) ev.push_back(a.achievement_ids[i].text + " @ " + where(a.achievement_ids[i]));
            for (size_t i = 0; i < a.achievement_strings.size() && ev.size() < 5; ++i) ev.push_back(a.achievement_strings[i].text + " @ " + where(a.achievement_strings[i]));
            rec(r, 3, "Inspect the achievement strings and their references (cross-references in Ghidra)",
                "the code that uses them leads to the unlock logic", ev);
        }
        if (gm && c.events.empty() && !c.hook.ok) {
            rec(r, 3, "Explore GameMaker events: write an events file (or 'record') and run again",
                "GameMaker ports often drop the achievement calls but keep the events that earned them", {"engine marker: GameMaker"},
                {"events/<TID>.txt"});
        }
    }
    // Tier 4: more data.
    size_t accepted = 0, ambiguous = 0;
    for (const auto& s : c.lists.sources) {
        accepted += s.status == "accepted";
        ambiguous += s.status == "ambiguous";
    }
    if (ambiguous) {
        rec(r, 4, "Choose the right external list (move it into the game folder, name it <TID>.txt or add a tid header)",
            "several lists of different games match by title; none was used", {std::to_string(ambiguous) + " ambiguous list(s)"});
    } else if (!accepted) {
        const std::string name = c.g.title.empty() ? "<game name or Steam app id>" : c.g.title;
        rec(r, 4, "Search for the PC achievement list: python tools/fetch_steam.py \"" + name + "\" --tid " +
                      (c.g.title_id.empty() ? "<TID>" : c.g.title_id) + " --out <lists dir>",
            "a PC list names the achievements and gives the ids by-name hooks and matching need", {}, {"external achievement list"});
    }
    if (!c.saves_done) {
        rec(r, 4, "Export save snapshots: before and after earning one achievement, plus an idle pair",
            "save fields are an independent way to find conditions, even without a hook", {}, {"saves/<snapshot>/"});
    } else if (c.saves.snapshots.size() < 2) {
        rec(r, 4, "Add a second save snapshot", "fields can only be found by comparing snapshots",
            {std::to_string(c.saves.snapshots.size()) + " snapshot"});
    } else {
        bool idle = false;
        for (const auto& s : c.saves.snapshots) idle = idle || s.event == "idle" || s.event == "none";
        if (!idle) {
            rec(r, 4, "Add an idle snapshot pair (snapshot.txt: event: idle)",
                "without one, playtime and timers can't be told apart from event-specific fields",
                {std::to_string(c.saves.snapshots.size()) + " snapshots, none idle"});
        }
    }
    if (c.main_ok && c.g.romfs_dir.empty() && (gm || c.engine("Godot") || c.engine("Unity (Mono)"))) {
        rec(r, 4, "Add the extracted RomFS (romfs/)", "this engine keeps the game's names in its data files, not in main",
            {"engine: " + jlist(a.engines)}, {"romfs/"});
    }
    // Tier 5: nothing automatic left.
    const bool evidence = !a.achievement_ids.empty() || !a.achievement_enums.empty() || c.hook.ok || c.saves.promising;
    if (c.main_ok && !evidence) {
        size_t syms = 0;
        for (const auto& s : a.symbols) syms += s.category == "achievement";
        rec(r, 5, "Manual reverse engineering required",
            "automated evidence is insufficient: no achievement id, enum, hook or save field",
            {"0 ids, 0 enums, " + std::to_string(syms) + " achievement symbols, hook: " + (c.hook_tried ? c.hook.why : std::string("not tried"))});
    }
    std::stable_sort(r.recommendations.begin(), r.recommendations.end(),
                     [](const Recommendation& x, const Recommendation& y) { return x.tier < y.tier; });
    res = std::to_string(r.recommendations.size()) + " recommendation(s)";
    return true;
}

} // namespace

bool Context::engine(const char* name) const { return std::find(a.engines.begin(), a.engines.end(), name) != a.engines.end(); }

const std::vector<Stage>& registry() {
    static const std::vector<Stage> stages = {
        {"main", 1, "main (NSO) -> engines, achievement ids / texts, symbols, save hints (analyzer::analyze)", preMain, runMain},
        {"romfs", 1, "romfs/ -> engine files, ids, enums, metadata copy (engines::scanGameFiles)", preRomfs, runRomfs},
        {"unity_il2cpp", 1,
         "global-metadata.dat (memory copy only for main's build) -> metadata summary, achievement enums (il2cpp)", preUnity, runUnity},
        {"unreal_reflection", 1, "main (Unreal) -> achievement UENUMs (hook::unrealAchievementEnums)", preUnreal, runUnreal},
        {"reference_lists", 1, "list providers -> accepted / ambiguous / rejected lists, merged definitions (reflist)", preLists, runLists},
        {"gamemaker_events", 1, "events file -> event hooks or recording request (hook::parseEvents)", preGameMaker, runGameMaker},
        {"hook", 3, "main + metadata / events / ids -> hook candidate, checks, package (hook::make*, as main.cpp chooses)", preHook, runHook},
        {"save_snapshots", 1, "saves/<snapshot>/ -> changing fields, categories, correlations (pc/saves)", preSaves, runSaves},
        {"candidates", 1, "all of the above -> engine confidence, resources, findings, achievement candidates", preCandidates, runCandidates},
        {"draft", 1, "analysis -> drafts/<id>.json + provenance, schema checks (analyzer::writeTrophyDraft)", preDraft, runDraft},
        {"validation", 1, "validation.txt -> tested_on_pc / validated_on_switch on generated candidates", preValidation, runValidation},
        {"recommend", 1, "report -> ranked next steps with evidence or missing prerequisites", preRecommend, runRecommend},
    };
    return stages;
}

std::string toolVersion() {
    std::string v = std::string("pipeline ") + kPipelineVersion;
#ifdef APP_VERSION_STR
    v += " app " APP_VERSION_STR;
#endif
    for (const auto& s : registry()) v += std::string(" ") + s.name + ":" + std::to_string(s.version);
    return v;
}

void fillIdentity(const GameInput& g, Report& r) {
    r.game.set("id", jstr(g.id));
    r.game.set("title_id", jstr(g.title_id));
    r.game.set("title", jstr(g.title));
    r.game.set("version", jstr(g.version));
    r.game.set("build_id", jstr(g.build_id));
    r.game.set("folder", jstr(g.dir));
    json::Value by = json::Value::array();
    for (const auto& s : g.identified_by) {
        json::Value x = json::Value::object();
        x.set("signal", jstr(s.signal));
        x.set("value", jstr(s.value));
        x.set("source", jstr(s.source));
        by.items.push_back(x);
        if (s.signal == "conflict") r.warnings.push_back("identity conflict: " + s.value);
    }
    r.game.set("identified_by", by);
    json::Value in = json::Value::object();
    in.set("main", jstr(g.main_path));
    in.set("main_format", jstr(g.main_format));
    in.set("metadata", jstr(g.metadata_path));
    in.set("metadata_memory_copy", jstr(g.metadata_mem_path));
    in.set("metadata_memory_build", jstr(g.metadata_mem_build));
    in.set("romfs", jstr(g.romfs_dir));
    in.set("nacp", jstr(g.nacp_path));
    in.set("info", jstr(g.info_path));
    in.set("events", jstr(g.events_path));
    in.set("saves", jstr(g.saves_dir));
    in.set("validation", jstr(g.validation_path));
    in.set("lists", jstrs(g.list_paths));
    r.game.set("inputs", in);
    r.game.set("eligible", jbool(g.eligible));
    r.game.set("why_not", jstr(g.why_not));
    if (r.engine.members.empty()) r.engine.set("confidence", jstr("none"));
}

void runGame(Context& c) {
    fillIdentity(c.g, c.r);
    for (const auto& s : registry()) {
        StageRun run;
        run.name = s.name;
        run.version = s.version;
        if (c.on_stage) c.on_stage(s.name);
        if (!c.crashed_stage.empty() && c.crashed_stage == s.name) {
            run.state = StageState::Failed;
            run.reason = "the previous run stopped in this stage (crash or interruption): not run again (--force retries it)";
            c.r.errors.push_back(std::string(s.name) + ": " + run.reason);
        } else {
            const std::string pre = s.prerequisite(c);
            if (!pre.empty()) {
                run.state = StageState::Skipped;
                run.reason = pre;
                if (pre.compare(0, 9, "missing: ") == 0) c.r.missing_prerequisites.push_back(std::string(s.name) + ": " + pre.substr(9));
            } else {
                std::string res;
                const bool ok = s.run(c, res);
                run.state = ok ? StageState::Completed : StageState::Failed;
                run.reason = res;
                if (!ok) c.r.errors.push_back(std::string(s.name) + ": " + res);
            }
        }
        if (c.log) c.log("  [" + std::string(stageStateName(run.state)) + "] " + s.name + ": " + run.reason);
        c.r.stages.push_back(run);
    }
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::u8path(c.game_out + "/work/main.bin"), ec);
}

bool checkTrophyList(const std::string& text, std::vector<std::string>& errors, std::vector<std::string>& warnings) {
    json::Value root;
    std::string why;
    if (!json::parse(text, root, why)) {
        errors.push_back("not JSON: " + why);
        return false;
    }
    if (!root.isObject()) {
        errors.push_back("not an object");
        return false;
    }
    const std::string tid = root.text("title_id");
    if (tid.empty()) errors.push_back("title_id missing");
    else if (!isTitleId(tid)) warnings.push_back("title_id \"" + tid + "\" is not 16 hex digits");
    if (!root.get("name") || !root.get("name")->isString()) errors.push_back("name missing");
    if (root.get("reader") && root.text("reader").empty()) warnings.push_back("reader is empty: no save reader guessed");
    const json::Value* achs = root.get("achievements");
    if (!achs || !achs->isArray()) {
        errors.push_back("achievements missing or not an array");
        return false;
    }
    std::vector<std::string> seen;
    size_t i = 0;
    for (const auto& a : achs->items) {
        const std::string where = "achievements[" + std::to_string(i++) + "]";
        if (!a.isObject()) {
            errors.push_back(where + ": not an object");
            continue;
        }
        const std::string id = a.text("id");
        if (id.empty()) errors.push_back(where + ": id missing");
        else if (std::find(seen.begin(), seen.end(), id) != seen.end()) errors.push_back(where + ": duplicate id \"" + id + "\"");
        else seen.push_back(id);
        if (a.text("name").empty()) errors.push_back(where + ": name missing");
        const json::Value* rule = a.get("rule");
        if (!rule) continue;   // an achievement without a rule is allowed (to fill in)
        if (!rule->isObject() || rule->text("type").empty()) {
            errors.push_back(where + ": rule has no type");
            continue;
        }
        const std::string type = rule->text("type");
        if (type == "count") {
            if (rule->text("path").empty()) errors.push_back(where + ": count rule without a path");
            if (rule->text("path") == "?") warnings.push_back(where + ": placeholder rule (path \"?\"): fill in before use");
            if (!rule->get("target")) errors.push_back(where + ": count rule without a target");
        } else if (type == "memory") {
            const json::Value* b = rule->get("builds");
            if (!b || !b->isObject() || b->members.empty()) errors.push_back(where + ": memory rule without builds");
            if (rule->text("value_type").empty() || rule->text("cmp").empty() || !rule->get("target")) {
                errors.push_back(where + ": memory rule needs value_type, cmp and target");
            }
        } else {
            warnings.push_back(where + ": rule type \"" + type + "\" isn't generated by this repo; TrophyNX's own schema decides");
        }
    }
    return errors.empty();
}

GameFiles folderGameFiles(const std::string& root) {
    GameFiles gf;
    gf.how = "extracted RomFS folder";
    std::error_code ec;
    for (const auto& f : listFiles(root, true)) {
        GameFile x;
        x.path = "/" + f;
        x.size = std::filesystem::file_size(std::filesystem::u8path(root + "/" + f), ec);
        if (!ec) gf.files.push_back(x);
    }
    gf.read = [root](const GameFile& f, u64 offset, void* buf, size_t n) {
        FILE* fp = std::fopen((root + f.path).c_str(), "rb");
        if (!fp) return false;
#ifdef _WIN32
        const bool sought = _fseeki64(fp, static_cast<long long>(offset), SEEK_SET) == 0;
#else
        const bool sought = fseeko(fp, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
        const bool ok = sought && std::fread(buf, 1, n, fp) == n;
        std::fclose(fp);
        return ok;
    };
    return gf;
}

} // namespace scout
