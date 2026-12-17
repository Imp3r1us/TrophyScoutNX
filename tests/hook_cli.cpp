// PC: makes the unlock hook from a copied main + global-metadata.dat, like the console app does.
// Usage: hook_cli <main_copy.nso> <global-metadata.dat> <out_dir> <TITLEID> [name] [reference list.txt]
#include "analyzer.h"
#include "hook.h"
#include "reflist.h"

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: hook_cli <main.nso> <global-metadata.dat> <out_dir> <TITLEID> [name]\n");
        return 2;
    }
    FILE* fp = std::fopen(argv[2], "rb");
    if (!fp) return 1;
    std::vector<u8> m;
    u8 buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) m.insert(m.end(), buf, buf + n);
    std::fclose(fp);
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
    hook::Result r = hook::make(argv[1], m, ids);
    if (r.ok && argc > 6) {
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
    }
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
        std::printf("hook %s at 0x%llX (w%u), cave 0x%llX\n", h.method.c_str(), (unsigned long long)h.address,
                    h.arg_register, (unsigned long long)h.cave);
    }
    std::printf("%zu achievements of %s, ips %zu bytes -> %s\n", r.achievements.size(), r.enum_name.c_str(),
                r.ips.size(), argv[3]);
    return 0;
}
