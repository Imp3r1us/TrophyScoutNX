// PC: makes the unlock hook from a copied main + global-metadata.dat, like the console app does.
// Usage: hook_cli <main_copy.nso> <global-metadata.dat or - for Unreal> <out_dir> <TITLEID> [name] [reference list.txt]
//        hook_cli <main_copy.nso> events=<events file>[+<global-metadata.dat>] <out_dir> <TITLEID> [name] [list.txt]
//        hook_cli <main_copy.nso> record <out_dir> <TITLEID> [name]                                     (GameMaker)
//        hook_cli <main_copy.nso> gamemaker <out_dir> <TITLEID> [name] [reference list.txt]   (achievement script, else record)
//        hook_cli --retarget <old hook.txt> <new main_copy.nso>   (where an old build's hooks are now; exit 1 when any
//                                                                   is ambiguous or missing: never guessed)
#include "analyzer.h"
#include "hook.h"
#include "reflist.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static int retargetMain(const char* old_txt, const char* new_main) {
    std::string text, why;
    if (FILE* f = std::fopen(old_txt, "rb")) {
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) text.append(buf, n);
        std::fclose(f);
    }
    hook::Info info;
    std::vector<hook::Retarget> rt;
    if (!hook::parseInfo(text, info, why) || !hook::retarget(new_main, info, rt, why)) {
        std::fprintf(stderr, "retarget: %s\n", why.c_str());
        return 2;
    }
    int bad = 0;
    for (const auto& t : rt) {
        std::printf("%s\n", hook::retargetLine(t).c_str());
        bad += t.status != "same" && t.status != "moved";
    }
    std::printf("%zu hook(s): %zu resolve uniquely, %d ambiguous or missing\n", rt.size(), rt.size() - static_cast<size_t>(bad), bad);
    return bad ? 1 : 0;
}

int main(int argc, char** argv) {
    if (const char* e = std::getenv("TS_DIRECT_REPORT")) hook::setDirectReport(std::string(e) == "1");
    if (argc == 4 && std::string(argv[1]) == "--retarget") return retargetMain(argv[2], argv[3]);
    if (argc < 5) {
        std::fprintf(stderr, "usage: hook_cli <main.nso> <global-metadata.dat> <out_dir> <TITLEID> [name]\n");
        return 2;
    }
    std::vector<u8> m;   // "-": no metadata (Unreal games)
    const std::string a2 = argv[2];
    std::vector<hook::EventSpec> events;
    if (a2.rfind("events=", 0) == 0) {
        std::string path = a2.substr(7);
        const size_t plus = path.find('+');   // events=<file>+<global-metadata.dat> (Unity methods)
        if (plus != std::string::npos) {
            if (FILE* mp = std::fopen(path.c_str() + plus + 1, "rb")) {
                u8 buf[65536];
                for (size_t n; (n = std::fread(buf, 1, sizeof(buf), mp)) > 0;) m.insert(m.end(), buf, buf + n);
                std::fclose(mp);
            }
            path.resize(plus);
        }
        FILE* fp = std::fopen(path.c_str(), "rb");
        if (!fp) return 1;
        std::string text;
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) text.append(buf, n);
        std::fclose(fp);
        std::string why;
        if (!hook::parseEvents(text, events, why)) {
            std::printf("events file: %s\n", why.c_str());
            return 1;
        }
    } else if (a2.rfind("record+", 0) == 0) {   // record+<global-metadata.dat>: Unity recording
        if (FILE* mp = std::fopen(a2.c_str() + 7, "rb")) {
            u8 buf[65536];
            for (size_t n; (n = std::fread(buf, 1, sizeof(buf), mp)) > 0;) m.insert(m.end(), buf, buf + n);
            std::fclose(mp);
        }
    } else if (a2 != "-" && a2 != "record" && a2 != "gamemaker" && a2 != "native" && a2 != "level5") {
        FILE* fp = std::fopen(argv[2], "rb");
        if (!fp) return 1;
        u8 buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) m.insert(m.end(), buf, buf + n);
        std::fclose(fp);
    }
    reflist::List l;
    std::vector<std::string> ids;
    if (argc > 6) {
        std::string why;
        if (!reflist::load(argv[6], l, why)) {
            std::printf("%s\n", why.c_str());
            return 1;
        }
        for (const auto& e : l.entries) {
            if (!e.id.empty()) ids.push_back(e.id);
        }
    }
    // GameMaker bytecode games: game.win (or data.win) next to main, read for the unlock script and its ids.
    gmvm::Script vm;
    bool have_vm = false;
    if (a2 == "gamemaker") {
        std::string dir = argv[1];
        const size_t slash = dir.find_last_of('/');
        dir = slash == std::string::npos ? std::string(".") : dir.substr(0, slash);
        for (const char* w : {"/game.win", "/data.win"}) {
            FILE* gp = std::fopen((dir + w).c_str(), "rb");
            if (!gp) continue;
            fseeko(gp, 0, SEEK_END);
            const u64 size = static_cast<u64>(ftello(gp));
            vm = gmvm::findUnlockScript(size, [&](u64 off, void* buf, size_t n) {
                return fseeko(gp, static_cast<off_t>(off), SEEK_SET) == 0 && std::fread(buf, 1, n, gp) == n;
            });
            std::fclose(gp);
            have_vm = true;
            break;
        }
    }
    hook::Result r = a2.rfind("record", 0) == 0 ? hook::makeRecord(argv[1], m)
                     : a2 == "gamemaker" ? hook::makeGameMaker(argv[1], ids, have_vm ? &vm : nullptr)
                     : a2 == "native"    ? hook::makeNative(argv[1], ids)
                     : a2 == "level5"    ? hook::makeLevel5(argv[1], argv[4])
                     : events.empty() ? hook::make(argv[1], m, ids)
                                      : hook::makeEvents(argv[1], events, m);
    if (r.ok && !events.empty()) {   // events files use the list's own ids
        for (auto& x : r.achievements) {
            for (const auto& y : l.entries) {
                if (y.id == x.name) {
                    x.display = y.name;
                    x.hidden = y.hidden;
                    x.desc = y.desc;
                }
            }
            std::printf("  %4lld %-26s %s\n", static_cast<long long>(x.value), x.name.c_str(), x.display.c_str());
        }
    } else if (r.ok && argc > 6) {
        Analysis a;
        AchievementEnum e;
        e.name = r.enum_name;
        for (const auto& x : r.achievements) e.members.push_back(EnumMember{x.name, x.value});
        a.achievement_enums.push_back(e);
        std::printf("%s: %zu of %zu matched\n", l.source.c_str(), reflist::apply(l, a), l.entries.size());
        for (auto& x : r.achievements) {
            const RefAchievement* ref = nullptr;
            for (const auto& y : a.reference) {
                if (r.by_name && y.id == x.name) ref = &y;
            }
            if (!ref) ref = analyzer::referenceFor(a, x.name);
            if (ref) {
                x.display = ref->name;
                x.desc = ref->desc;
                x.hidden = ref->hidden;
            }
            std::printf("  %4lld %-24s %s\n", static_cast<long long>(x.value), x.name.c_str(),
                        ref ? (ref->name + " (" + ref->how + ")").c_str() : ": not in the list");
        }
        // Same as the console app: numbered lists in the enum's order when the names didn't match.
        size_t named = 0;
        std::vector<std::string> ref_ids;
        std::vector<long long> values;
        for (const auto& y : a.reference) ref_ids.push_back(y.id);
        for (const auto& x : r.achievements) {
            named += !x.display.empty();
            values.push_back(x.value);
        }
        if (!r.by_name && named * 2 < values.size()) {
            std::string how;   // as main.cpp's nameByNumber
            const std::vector<int> num = reflist::forValues(a.reference, values, r.enum_name.find("Sony") != std::string::npos, how);
            size_t n = 0;
            for (size_t k = 0; k < num.size(); ++k) {
                if (num[k] < 0) continue;
                const RefAchievement& y = a.reference[static_cast<size_t>(num[k])];
                r.achievements[k].display = y.name;
                r.achievements[k].desc = y.desc;
                r.achievements[k].hidden = y.hidden;
                ++n;
            }
            std::printf("numbered ids: %zu of %zu achievements named by number\n", n, values.size());
            for (size_t k = 0; k < num.size() && k < 4; ++k) {
                std::printf("  %4lld %-40s %s\n", values[k], r.achievements[k].name.c_str(), r.achievements[k].display.c_str());
            }
        }
    }
    hook::summarize(r);
    hook::verify(argv[1], r);   // a patch that fails its structural check is "no hook" (corpus.sh: a regression)
    for (const auto& l : r.log) std::printf("%s\n", l.c_str());
    if (!r.ok) {
        std::printf("no hook: %s\n", r.why.c_str());
        return 1;
    }
    std::string why;
    if (!hook::writeFiles(r, argv[3], argv[4], argc > 5 ? argv[5] : argv[4], why)) {
        std::printf("%s\n", why.c_str());
        return 1;
    }
    for (const auto& h : r.hooks) {
        if (r.record && &h != &r.hooks.front() && &h != &r.hooks.back()) continue;
        std::printf("hook %s at 0x%llX (w%u), cave 0x%llX\n", h.method.c_str(), (unsigned long long)h.address,
                    h.arg_register, (unsigned long long)h.cave);
    }
    std::printf("%zu achievements of %s, ips %zu bytes -> %s\n", r.achievements.size(), r.enum_name.c_str(),
                r.ips.size(), argv[3]);
    return 0;
}
