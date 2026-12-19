// PC check: runs the console's analyzer on a copied main (work/<TID>/main_copy.nso) and writes the same report
// the Switch writes (main only; the game files need the console).
// Usage: analyze_main <main.nso> <out_dir> <TID> [--meta <global-metadata.dat>] [--ref <list.txt>]
#include "analyzer.h"
#include "engines.h"
#include "nso.h"
#include "hook.h"

#include <algorithm>
#include "reflist.h"

#include <cstdio>
#include <string>
#include <vector>

static std::vector<u8> readAll(const char* path) {
    std::vector<u8> m;
    FILE* fp = std::fopen(path, "rb");
    if (!fp) return m;
    u8 buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;) m.insert(m.end(), buf, buf + n);
    std::fclose(fp);
    return m;
}

// analyze_main --metadata <global-metadata.dat>: every enum, achievement ones first.
static int dumpEnums(const char* path) {
    const std::vector<u8> m = readAll(path);
    if (m.empty()) return 1;
    std::string why;
    const auto enums = engines::il2cppEnums(m, why);
    std::printf("%s: %zu enums%s%s\n", path, enums.size(), why.empty() ? "" : ": ", why.c_str());
    for (const auto& e : enums) {
        if (!analyzer::isAchievementEnumName(e.name) && !analyzer::isAchievementEnumName(e.ns)) continue;
        std::printf("== %s%s%s (%zu)\n", e.ns.c_str(), e.ns.empty() ? "" : ".", e.name.c_str(), e.members.size());
        for (const auto& mbr : e.members) {
            std::printf("  %6lld  %s%s\n", static_cast<long long>(mbr.value), mbr.name.c_str(),
                        analyzer::isSentinelMember(mbr.name) ? "  (sentinel, left out)" : "");
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--metadata") return dumpEnums(argv[2]);
    if (argc < 4) {
        std::fprintf(stderr, "usage: analyze_main <main.nso> <out_dir> <TITLEID>\n");
        return 2;
    }
    const std::string out = argv[2], tid = argv[3];
    const std::string bin = out + "/" + tid + "_main.bin";
    const NsoDecompressResult layout = nso::parseAndDecompressNso(argv[1], bin);
    if (!layout.success) {
        std::fprintf(stderr, "%s: %s\n", tid.c_str(), layout.error.c_str());
        return 1;
    }
    Analysis a = analyzer::analyze(bin, layout);
    std::remove(bin.c_str());
    analyzer::guessReader(a);
    // Unreal: achievement enums from main's reflection data, like the console app.
    if (std::find(a.engines.begin(), a.engines.end(), "Unreal Engine") != a.engines.end()) {
        std::string why;
        std::vector<engines::Il2cppEnum> ue;
        for (const auto& e : hook::unrealAchievementEnums(argv[1], why)) {
            engines::Il2cppEnum x;
            x.name = e.name;
            for (const auto& m : e.members) x.members.push_back(EnumMember{m.name, m.value});
            ue.push_back(x);
        }
        std::printf("unreal: %zu achievement enum(s)\n", engines::addAchievementEnums(ue, "main (Unreal reflection data)", a));
    }
    for (int i = 4; i + 1 < argc; i += 2) {
        const std::string opt = argv[i];
        if (opt == "--meta") {
            std::string why;
            engines::addAchievementEnums(engines::il2cppEnums(readAll(argv[i + 1]), why), "global-metadata.dat", a);
        } else if (opt == "--ref") {
            reflist::List l;
            std::string why;
            if (!reflist::load(argv[i + 1], l, why)) {
                std::fprintf(stderr, "%s\n", why.c_str());
                return 1;
            }
            // Reverse search: main's strings read again with the list known.
            reflist::Finder finder(l);
            const std::string bin2 = out + "/" + tid + "_main_rev.bin";
            const NsoDecompressResult lay2 = nso::parseAndDecompressNso(argv[1], bin2);
            if (lay2.success) {
                analyzer::analyze(bin2, lay2, nullptr,
                                  [&finder](const std::string& s, const std::string& w, u64 o) { finder.onString(s, w, o); });
            }
            std::remove(bin2.c_str());
            for (int k = 4; k + 1 < argc; k += 2) {   // and the metadata's names / literals, as the console reads them
                if (std::string(argv[k]) != "--meta") continue;
                std::string mwhy;
                for (const auto& ms : engines::il2cppStrings(readAll(argv[k + 1]), mwhy)) {
                    finder.onString(ms, "romfs:global-metadata.dat", 0);
                }
            }
            std::printf("%s: %zu of %zu matched, %zu seen in main's strings\n", l.source.c_str(),
                        reflist::apply(l, a, lay2.success ? &finder : nullptr), l.entries.size(), finder.entriesSeen());
        }
    }
    std::string err;
    analyzer::writeReport(out + "/" + tid + "_analysis.txt", tid, tid, layout, a, err);
    analyzer::writeTrophyDraft(out + "/" + tid + ".json", tid, tid, a, err);
    std::printf("%s ids %zu, texts %zu, saves %zu, keys %zu, symbols %zu\n", tid.c_str(), a.achievement_ids.size(),
                a.achievement_strings.size(), a.save_hints.size(), a.key_candidates.size(), a.symbols.size());
    return 0;
}
