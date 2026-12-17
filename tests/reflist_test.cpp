// Reference lists: file formats, word splitting, matching (COCOON's Switch enum against its Steam ids).
#include "analyzer.h"
#include "reflist.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
#define RCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

std::string joinWords(const std::string& s) {
    std::string o;
    for (const auto& w : reflist::words(s)) o += (o.empty() ? "" : " ") + w;
    return o;
}
} // namespace

int runReflistTests() {
    // words: camel case, digits, prefixes, scopes
    RCHECK(joinWords("ACH_CLK_MOON_4") == "clk moon 4");
    RCHECK(joinWords("Moon_Cloak4") == "moon cloak 4");
    RCHECK(joinWords("SunBoss_Completed") == "sun boss completed");
    RCHECK(joinWords("EAchievement::BOSS_RUSH") == "boss rush");
    RCHECK(joinWords("NEW_ACHIEVEMENT_1_5") == "new 1 5");
    RCHECK(joinWords("HTMLParser") == "html parser");

    // formats
    reflist::List l;
    std::string why;
    RCHECK(reflist::parse("\xEF\xBB\xBF# source: Steam 1 TEST\nACH_A | Alpha | First one | hidden\nACH_B | Beta | Second\n", l, why));
    RCHECK(l.source == "Steam 1 TEST" && l.entries.size() == 2 && l.entries[0].id == "ACH_A" && l.entries[0].hidden &&
           l.entries[1].name == "Beta" && l.entries[1].desc == "Second" && !l.entries[1].hidden);
    reflist::List ps4;
    RCHECK(reflist::parse("Platinum Hero | Get every trophy\nFirst Steps | Finish the tutorial\n", ps4, why));
    RCHECK(ps4.entries.size() == 2 && ps4.entries[0].id.empty() && ps4.entries[0].name == "Platinum Hero");
    reflist::List pairs;
    RCHECK(reflist::parse("Platinum Hero\nGet every trophy\n\nFirst Steps\nFinish the tutorial\n", pairs, why));
    RCHECK(pairs.entries.size() == 2 && pairs.entries[1].name == "First Steps" && pairs.entries[1].desc == "Finish the tutorial");
    reflist::List empty;
    RCHECK(!reflist::parse("# nothing\n\n", empty, why));

    // similarity
    std::string how;
    reflist::Entry e{"ACH_BOSS_RUSH", "Rushed", "", false};
    RCHECK(reflist::similarity("BOSS_RUSH", e, how) == 100 && how == "id");
    reflist::Entry n{"", "Game Completed", "", false};
    RCHECK(reflist::similarity("Game_Completed", n, how) == 90 && how == "name");
    reflist::Entry c{"ACH_CLK_MOON_4", "Loophole Maneuvers", "", false};
    RCHECK(reflist::similarity("Moon_Cloak4", c, how) > 0 && how == "guess");
    RCHECK(reflist::similarity("Moon_Cloak3", c, how) == 0);      // numbers differ
    RCHECK(reflist::similarity("Moon_Bullet4", c, how) == 0);     // bul != clk
    reflist::Entry abl{"ACH_TRA_ABL", "Pathfinder", "", false};
    RCHECK(reflist::similarity("Ability_Transversium", abl, how) > 0);
    RCHECK(reflist::similarity("Ability_Teleport", abl, how) == 0);

    // COCOON: 18 Switch enum values, 17 Steam achievements (Moon_Bullet3 isn't on Steam)
    reflist::List steam;
    RCHECK(reflist::parse("ACH_TRA_MOON_1|a|\nACH_TRA_MOON_2|b|\nACH_TRA_MOON_3|c|\nACH_BUL_MOON_1|d|\nACH_BUL_MOON_2|e|\n"
                          "ACH_CLK_MOON_1|f|\nACH_CLK_MOON_2|g|\nACH_CLK_MOON_3|h|\nACH_CLK_MOON_4|i|\nACH_TEL_MOON_1|j|\n"
                          "ACH_TEL_MOON_2|k|\nACH_COMPLETE_GAME|l|\nACH_TRA_ABL|m|\nACH_CLK_ABL|n|\nACH_TEL_ABL|o|\n"
                          "ACH_BUL_ABL|p|\nACH_COMPLETE_SUN|q|\n", steam, why));
    Analysis a;
    AchievementEnum en;
    en.name = "Geometric.Achievements.AchievementType";
    const char* members[] = {"Moon_Transversium1", "Moon_Transversium2", "Moon_Transversium3", "Moon_Bullet1",
                             "Moon_Bullet2", "Moon_Bullet3", "Moon_Cloak1", "Moon_Cloak2", "Moon_Cloak3", "Moon_Cloak4",
                             "Moon_Teleport1", "Moon_Teleport2", "Game_Completed", "Ability_Transversium",
                             "Ability_Cloak", "Ability_Teleport", "Ability_Bullet", "SunBoss_Completed"};
    s64 v = 1;
    for (const char* m : members) en.members.push_back(EnumMember{m, v++});
    a.achievement_enums.push_back(en);
    RCHECK(reflist::apply(steam, a) == 17);
    auto is = [&](const char* found, const char* id) {
        const RefAchievement* r = analyzer::referenceFor(a, found);
        return r && r->id == id;
    };
    RCHECK(is("Moon_Transversium3", "ACH_TRA_MOON_3"));
    RCHECK(is("Moon_Cloak4", "ACH_CLK_MOON_4"));
    RCHECK(is("Ability_Bullet", "ACH_BUL_ABL"));
    RCHECK(is("Game_Completed", "ACH_COMPLETE_GAME"));
    RCHECK(is("SunBoss_Completed", "ACH_COMPLETE_SUN"));
    RCHECK(analyzer::referenceFor(a, "Moon_Bullet3") == nullptr);

    // Numbered Steam ids in the enum's order (DRAGON QUEST I & II HD-2D: ACHIEVEMENT_00 = EAchievement 0).
    {
        std::vector<std::string> ids;
        for (int i = 0; i < 48; ++i) ids.push_back((i < 10 ? "ACHIEVEMENT_0" : "ACHIEVEMENT_") + std::to_string(i));
        std::vector<long long> values;
        for (int i = 0; i < 48; ++i) values.push_back(i);
        std::vector<int> n = reflist::byNumber(ids, values);
        RCHECK(n.size() == 48 && n[0] == 0 && n[2] == 2 && n[47] == 47);
        // Counting from 1: ACH_1 is value 0.
        std::vector<std::string> one;
        for (int i = 1; i <= 48; ++i) one.push_back("ACH_" + std::to_string(i));
        n = reflist::byNumber(one, values);
        RCHECK(n[0] == 0 && n[47] == 47);
        // Not numbered (COCOON's ids) or too different in size: nothing.
        n = reflist::byNumber({"ACH_CLK_MOON_4", "ACH_BUL_ABL"}, {0, 1});
        RCHECK(n[0] == -1 && n[1] == -1);
        n = reflist::byNumber(std::vector<std::string>(ids.begin(), ids.begin() + 10), values);
        RCHECK(n[0] == -1);
    }
    // apply(): names that don't match, numbered ids -> matched by number.
    {
        reflist::List l;
        std::string why;
        RCHECK(reflist::parse("ACHIEVEMENT_00 | Living Legend | all\nACHIEVEMENT_01 | The Quest Begins | out\n"
                              "ACHIEVEMENT_02 | Robbin' Who? | Kandata\n", l, why));
        Analysis d;
        AchievementEnum e;
        e.name = "EAchievement";
        e.members = {EnumMember{"PLATINUM", 0}, EnumMember{"ACHIEVEMENT_DQ1_FIELD", 1}, EnumMember{"ACHIEVEMENT_DQ1_DEFEAT_Kandata", 2}};
        d.achievement_enums.push_back(e);
        RCHECK(reflist::apply(l, d) == 3);
        const RefAchievement* k = analyzer::referenceFor(d, "ACHIEVEMENT_DQ1_DEFEAT_Kandata");
        RCHECK(k && k->name == "Robbin' Who?" && k->how == "number");
    }

    std::printf(g_fail ? "reflist: %d FAILURE(S)\n" : "reflist: all checks passed\n", g_fail);
    return g_fail;
}
