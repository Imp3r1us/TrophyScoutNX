#include "providers.h"

#include "json.h"
#include "report.h"

#include <algorithm>

namespace scout {

namespace {

std::string upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    }
    return s;
}

std::string baseName(const std::string& p) {
    const size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? p : p.substr(s + 1);
}

bool load(const std::string& provider, const std::string& path, ListSource& out) {
    std::string why;
    out.provider = provider;
    out.path = path;
    if (!reflist::load(path, out.list, why)) {
        out.status = "rejected";
        out.why = why;
        return false;
    }
    out.url = out.list.metaValue("url");
    out.retrieved = out.list.metaValue("retrieved");
    out.tid = upper(out.list.metaValue("tid"));
    out.title = out.list.metaValue("title");
    out.appid = out.list.metaValue("appid");
    return true;
}

void sig(ListSource& s, const std::string& what, bool strong) {
    s.signals.push_back(what);
    s.strong = s.strong || strong;
}

} // namespace

std::string normText(const std::string& s) {
    std::string o;
    bool space = false;
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (static_cast<unsigned char>(c) >= 0x80)) {
            if (space && !o.empty()) o += ' ';
            o += c;
            space = false;
        } else {
            space = true;
        }
    }
    return o;
}

std::vector<ListSource> GameFolderProvider::find(const GameInput& g) const {
    std::vector<ListSource> out;
    for (const auto& p : g.list_paths) {
        ListSource s;
        if (load(name(), p, s)) sig(s, "in the game's folder", true);
        out.push_back(s);
    }
    return out;
}

std::vector<ListSource> ListsDirProvider::find(const GameInput& g) const {
    std::vector<ListSource> out;
    if (dir_.empty()) return out;
    const std::string title = normText(g.title);
    for (const auto& f : listFiles(dir_, false)) {
        if (f.size() < 5 || f.compare(f.size() - 4, 4, ".txt") != 0) continue;
        const std::string stem = upper(f.substr(0, f.size() - 4));
        ListSource s;
        if (!load(name(), dir_ + "/" + f, s)) {
            if (!g.title_id.empty() && stem == g.title_id) out.push_back(s);   // ours, but unreadable: say so
            continue;
        }
        if (!g.title_id.empty() && stem == g.title_id) sig(s, "file named after the title id", true);
        if (!g.title_id.empty() && s.tid == g.title_id) sig(s, "tid header is the title id", true);
        if (!g.steam_appid.empty() && s.appid == g.steam_appid) sig(s, "appid header is the game's steam_appid", true);
        const std::string lt = normText(s.title.empty() ? s.list.source : s.title);
        const std::string tail = " " + title;   // "steam 1497440 cocoon" names "cocoon"
        const bool ends = lt.size() > tail.size() && lt.compare(lt.size() - tail.size(), tail.size(), tail) == 0;
        if (!title.empty() && !lt.empty() && (lt == title || ends)) {
            sig(s, "title \"" + (s.title.empty() ? s.list.source : s.title) + "\" is the game's", false);
        }
        if (s.signals.empty()) continue;   // nothing says it's this game
        if (!s.tid.empty() && !g.title_id.empty() && s.tid != g.title_id) {
            s.status = "rejected";
            s.why = "its tid header names another title (" + s.tid + ")";
        }
        out.push_back(s);
    }
    return out;
}

std::vector<MergedEntry> dedupe(const std::vector<ListSource>& accepted) {
    std::vector<MergedEntry> out;
    for (const auto& s : accepted) {
        const std::string label = s.list.source + " (" + s.provider + ": " + s.path + ")";
        for (const auto& e : s.list.entries) {
            const std::string kid = normKey(e.id), kname = normText(e.name);
            MergedEntry* m = nullptr;
            for (auto& x : out) {
                if ((!kid.empty() && normKey(x.entry.id) == kid) || (!kname.empty() && normText(x.entry.name) == kname)) {
                    m = &x;
                    break;
                }
            }
            if (!m) {
                out.push_back(MergedEntry());
                m = &out.back();
                m->entry = e;
            } else {
                if (m->entry.id.empty()) m->entry.id = e.id;
                if (m->entry.desc.empty()) m->entry.desc = e.desc;
                m->entry.hidden = m->entry.hidden || e.hidden;
            }
            if (std::find(m->sources.begin(), m->sources.end(), label) == m->sources.end()) m->sources.push_back(label);
            m->originals.push_back(e);
        }
    }
    return out;
}

ListResolution resolveLists(const GameInput& g, const std::vector<const ListProvider*>& providers,
                            const std::vector<std::string>& found_ids, const std::string& cache_dir) {
    ListResolution r;
    for (const ListProvider* p : providers) {
        for (auto& s : p->find(g)) {
            bool dup = false;
            for (const auto& x : r.sources) dup = dup || x.path == s.path;
            if (!dup) r.sources.push_back(s);
        }
    }
    // Corroboration by the game's own ids.
    for (auto& s : r.sources) {
        if (!s.status.empty()) continue;
        for (const auto& m : reflist::match(s.list, found_ids)) s.id_overlap += m.ref >= 0 && m.how == "id";
        if (s.id_overlap) s.signals.push_back(std::to_string(s.id_overlap) + " of its ids found in the game");
    }
    std::vector<ListSource*> weak;
    for (auto& s : r.sources) {
        if (!s.status.empty()) continue;
        if (s.strong) {
            s.status = "accepted";
            continue;
        }
        const size_t need = std::min<size_t>(3, s.list.entries.size());
        if (s.id_overlap >= need && need > 0) {
            weak.push_back(&s);
        } else {
            s.status = "rejected";
            s.why = "title alone is not enough (" + std::to_string(s.id_overlap) + " ids corroborate it, " +
                    std::to_string(need) + " needed)";
        }
    }
    // Weak lists that disagree on which game they are (appid / source): ambiguous, none used.
    bool differ = false;
    for (size_t i = 1; i < weak.size(); ++i) {
        const std::string a = weak[0]->appid.empty() ? weak[0]->list.source : weak[0]->appid;
        const std::string b = weak[i]->appid.empty() ? weak[i]->list.source : weak[i]->appid;
        differ = differ || a != b;
    }
    for (ListSource* s : weak) {
        if (differ) {
            s->status = "ambiguous";
            s->why = std::to_string(weak.size()) + " lists of different games match by title: pick one (put it in the game's "
                     "folder, name it <TID>.txt or add a tid header)";
        } else {
            s->status = "accepted";
        }
    }

    std::vector<ListSource> accepted;
    for (const auto& s : r.sources) {
        if (s.status == "accepted") accepted.push_back(s);
    }
    r.merged = dedupe(accepted);
    for (size_t i = 0; i < accepted.size(); ++i) r.combined.source += (i ? " + " : "") + accepted[i].list.source;
    for (const auto& m : r.merged) r.combined.entries.push_back(m.entry);

    if (!cache_dir.empty()) {
        json::Value prov = json::Value::array();
        for (const auto& s : r.sources) {
            std::string text;
            if (!readFile(s.path, text, 4u << 20)) continue;
            const std::string cached = cache_dir + "/" + s.provider + "_" + baseName(s.path);
            writeFile(cached, text);
            json::Value o = json::Value::object();
            o.set("path", jstr(s.path));
            o.set("cached_copy", jstr(cached));
            o.set("content_hash", jstr(std::to_string(fnv1a64(text))));
            o.set("source", jstr(s.list.source));
            o.set("url", jstr(s.url));
            o.set("retrieved", jstr(s.retrieved));
            o.set("status", jstr(s.status));
            prov.items.push_back(o);
        }
        if (!prov.items.empty()) writeFile(cache_dir + "/provenance.json", json::write(prov));
    }
    return r;
}

} // namespace scout
