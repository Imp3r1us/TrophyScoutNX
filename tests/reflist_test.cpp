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
    // forValues(): Sony trophy ids 0..49 (0 = the Platinum) and Steam's ACHIEVEMENT_000..049 (Persona 4 Golden: TROPHY_34
    // is ACHIEVEMENT_034, The Other Self, checked in-game), a PSN list without ids by position, and refusals.
    {
        std::vector<long long> ids;
        for (int i = 0; i < 50; ++i) ids.push_back(i);
        std::vector<RefAchievement> steam;
        for (int i = 0; i < 50; ++i) {
            char b[24];
            std::snprintf(b, sizeof(b), "ACHIEVEMENT_%03d", i);
            RefAchievement x;
            x.id = b;
            x.name = "n" + std::to_string(i);
            steam.push_back(x);
        }
        std::string how;
        std::vector<int> n = reflist::forValues(steam, ids, true, how);
        RCHECK(how == "number" && n[0] == 0 && n[34] == 34 && n[49] == 49);
        // A PSN list (names only), Platinum first: by position.
        std::vector<RefAchievement> psn = steam;
        for (auto& x : psn) x.id.clear();
        n = reflist::forValues(psn, ids, true, how);
        RCHECK(how.rfind("position", 0) == 0 && n[0] == 0 && n[34] == 34);
        // Without the Platinum (49 entries): entry 0 is trophy 1.
        std::vector<RefAchievement> nopl(psn.begin() + 1, psn.end());
        n = reflist::forValues(nopl, ids, true, how);
        RCHECK(n[0] == -1 && n[1] == 0 && n[34] == 33 && n[49] == 48);
        // Counts that disagree, or a hook that isn't Sony: no names by position.
        std::vector<RefAchievement> short_list(psn.begin(), psn.begin() + 40);
        n = reflist::forValues(short_list, ids, true, how);
        RCHECK(how.empty() && n[34] == -1);
        n = reflist::forValues(psn, ids, false, how);
        RCHECK(how.empty() && n[0] == -1);        // A Sony hook with 64 default slots (Persona 5 Royal's TROPHY_REQUEST) and a PSN list TROPHY_000..050: trophy n
        // is slot n. Not for a hook that isn't Sony, nor for a list with other ids.
        std::vector<long long> open64;
        for (int i = 0; i < 64; ++i) open64.push_back(i);
        std::vector<RefAchievement> tt;
        for (int i = 0; i <= 50; ++i) {
            char b[24];
            std::snprintf(b, sizeof(b), "TROPHY_%03d", i);
            RefAchievement x;
            x.id = b;
            x.name = "t" + std::to_string(i);
            tt.push_back(x);
        }
        n = reflist::forValues(tt, open64, true, how);
        RCHECK(how == "PSN trophy number" && n[0] == 0 && n[50] == 50 && n[51] == -1 && n[63] == -1);
        n = reflist::forValues(tt, open64, false, how);
        RCHECK(n[1] == -1);
        n = reflist::forValues(steam, open64, true, how);
        RCHECK(n[1] == -1);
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

    // Reverse search: the list's ids / names / descriptions in any string, keys beside them, linking by key.
    {
        RCHECK(reflist::normalise("Don't Hang Up!") == " don t hang up ");
        RCHECK(reflist::normalise("ACH_ClkMoon4") == " ach clk moon 4 ");
        RCHECK(reflist::stripKeySuffix("STR_NOHIT_DESC") == "nohit");
        RCHECK(reflist::stripKeySuffix("achievements.boss_rush.title") == "achievements_boss_rush");
        RCHECK(reflist::keyBeside("{\"id\": \"ACH_BOSS\", \"name\": \"Boss Rush\"}", "") == "ACH_BOSS");
        RCHECK(reflist::keyBeside("Boss Rush", "TROPHY_17_TITLE") == "TROPHY_17_TITLE");
        RCHECK(reflist::keyBeside("Boss Rush", "Defeat them all") == "");

        reflist::List l;
        std::string why;
        RCHECK(reflist::parse("ACH_BOSS_RUSH | Boss Rush Champion | Defeat every boss in a row\n"
                              "ACH_SECRET | Untouchable | Finish without taking damage\n"
                              "ACH_HERO | Hero | Save them\n", l, why));
        reflist::Finder f(l);
        f.onString("SetFlag ACH_BOSS_RUSH now", ".rodata", 0x10);
        f.onString("ACH_BOSS_RUSH_2", ".rodata", 0x20);                  // another achievement: not this one
        f.onString("achievementBossRush", ".rodata", 0x30);              // same words
        f.onString("TROPHY_17_TITLE", "romfs:/loc.bin", 0);
        f.onString("Boss Rush Champion", "romfs:/loc.bin", 16);           // its key is the string before
        f.onString("Finish without taking damage!", "romfs:/loc.bin", 40);
        f.onString("STR_NOHIT_DESC", "romfs:/loc.bin", 80);              // ... or the one after
        f.onString("Hero", "romfs:/loc.bin", 96);                        // too short a name to search
        f.onString("_IsUserSecret", ".rodata", 0x40);                    // a one-word id only as a whole string
        f.onString("ACH_SECRET_%02d", ".rodata", 0x50);                  // a format
        f.onString("EffectUntouchableSea", ".rodata", 0x60);             // a name inside an identifier
        f.onString("Item.UntouchableBlade, Assembly", ".rodata", 0x64);  // ... or a word of one
        f.onString("Finish without taking damage, then explain to the user why the destination array has no room", ".rodata", 0x68);
        RCHECK(f.count(0) == 3 && f.sightings(0)[0].kind == "id" && f.sightings(0)[1].kind == "id~");
        RCHECK(f.sightings(0).size() == 3 && f.sightings(0)[2].kind == "name" && f.sightings(0)[2].beside == "TROPHY_17_TITLE");
        RCHECK(f.count(1) == 1 && f.sightings(1)[0].kind == "desc" && f.sightings(1)[0].beside == "STR_NOHIT_DESC");
        RCHECK(f.count(2) == 0 && f.entriesSeen() == 2 && f.strings() == 13);
        f.onString("secret", ".rodata", 0x70);                           // ... and as one
        RCHECK(f.count(1) == 2 && f.sightings(1)[1].kind == "id~");

        Analysis a;
        AchievementEnum e;
        e.name = "Trophy";
        e.members = {EnumMember{"BossRush", 0}, EnumMember{"NoHit", 1}};
        a.achievement_enums.push_back(e);
        RCHECK(reflist::apply(l, a, &f) == 2);
        RCHECK(a.reference[0].found == "BossRush" && a.reference[0].how == "id" && a.reference[0].seen_count == 3);
        RCHECK(a.reference[1].found == "NoHit" && a.reference[1].how == "text" && a.reference[1].key == "STR_NOHIT_DESC");
        RCHECK(a.reference[2].found.empty() && a.reference[2].seen.empty());
    }

    std::printf(g_fail ? "reflist: %d FAILURE(S)\n" : "reflist: all checks passed\n", g_fail);
    return g_fail;
}
