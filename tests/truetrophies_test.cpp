// TrueTrophies' sitemap, candidates and trophy pages (source/truetrophies.*), on synthetic pages laid out like the
// site's (2026-12): <li style="--t:N..."><a class="title" ...>name</a><p ... class="t ...">description</p>.
#include "truetrophies.h"

#include <cstdio>
#include <string>

#define TCHECK(cond)                                                                \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

int runTrueTrophiesTests() {
    int failures = 0;
    const std::string xml =
        "<?xml version=\"1.0\"?><urlset>"
        "<url><loc>https://www.truetrophies.com/game/Persona-4-Golden-Japanese-Vita/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Persona-4-Golden-European-Vita/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Persona-4-Golden-Vita/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Persona-4-Arena-Ultimax-PS3/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Ni-No-Kuni-Wrath-Of-The-White-Witch-Remastered/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Ni-no-Kuni-Wrath-of-the-White-Witch/trophies</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Undertale/walkthrough</loc></url>"
        "<url><loc>https://www.truetrophies.com/game/Undertale/trophies</loc></url>"
        "</urlset>";
    const auto paths = truetrophies::pathsFromSitemap(xml);
    TCHECK(paths.size() == 7 && paths[0] == "/game/Persona-4-Golden-Japanese-Vita/trophies");

    auto p4 = truetrophies::candidates(paths, "Persona 4 Golden");
    TCHECK(p4.size() == 3);
    if (p4.size() == 3) {
        TCHECK(p4[0].path == "/game/Persona-4-Golden-Vita/trophies" && p4[0].platform == "Vita" && p4[0].region.empty());
        TCHECK(p4[1].region == "European" && p4[2].region == "Japanese");
    }
    auto nnk = truetrophies::candidates(paths, "Ni no Kuni: Wrath of the White Witch\xE2\x84\xA2");
    TCHECK(nnk.size() == 2 && nnk.size() == 2 && nnk[0].path == "/game/Ni-no-Kuni-Wrath-of-the-White-Witch/trophies" &&
           nnk[1].path == "/game/Ni-No-Kuni-Wrath-Of-The-White-Witch-Remastered/trophies");
    TCHECK(truetrophies::candidates(paths, "UNDERTALE").size() == 1);
    TCHECK(truetrophies::candidates(paths, "Persona").empty());   // a prefix alone is another game
    TCHECK(truetrophies::key("Assassin's Creed\xC2\xAE II") == "assassinscreedii");

    const std::string html =
        "<ul class=\"ach-panels\"><li style=\"--t:0;--y:0;--w:0\" id=\"0_0_0\"  ><a class=\"title\" data-af=\"880\" "
        "href=\"/t1/all-trophy\">Golden Completed</a><p class=\"t p\">Earn all trophies</p><span class=\"tile\"> "
        "</span></li><li style=\"--t:1;--y:1;--w:0\" id=\"1_1_0\" class=\"show\" data-secret=\"trophy\"><a "
        "class=\"title\" href=\"/t2/x\">A Prince Appears</a><p data-af=\" (Secret)\" class=\"t b\">Rescue Yukiko "
        "Amagi</p></li></ul><ul class=\"ach-panels\"><li style=\"--t:2;--y:2;--w:0\" id=\"2_2_0\"><a class=\"title\" "
        "href=\"/t3/y\">A True Man&#39;s Stand</a><p class=\"t s\">Rescue <b>Kanji</b> &amp; | friends&#x2122;</p>"
        "</li><li style=\"--t:3\"><a class=\"title\" href=\"/t4/z\"></a><p>no name: left out</p></li></ul>";
    const auto e = truetrophies::parseTrophies(html);
    TCHECK(e.size() == 3);
    if (e.size() == 3) {
        TCHECK(e[0].id == "TROPHY_000" && e[0].name == "Golden Completed" && e[0].desc == "Earn all trophies" && !e[0].hidden);
        TCHECK(e[1].id == "TROPHY_001" && e[1].hidden && e[1].desc == "Rescue Yukiko Amagi");
        TCHECK(e[2].name == "A True Man's Stand" && e[2].desc == "Rescue Kanji & / friends\xE2\x84\xA2");
    }
    const std::string t = truetrophies::listText("/game/Persona-4-Golden-Vita/trophies", "2026-12-21T00:00:00Z",
                                                 "010062B01525C000", e);
    TCHECK(t.find("# source: TrueTrophies Persona-4-Golden-Vita\n") != std::string::npos);
    TCHECK(t.find("TROPHY_001 | A Prince Appears | Rescue Yukiko Amagi | hidden\n") != std::string::npos);
    TCHECK(truetrophies::fits(50, 50) && truetrophies::fits(49, 50) && truetrophies::fits(7, 0));
    TCHECK(!truetrophies::fits(51, 50) && !truetrophies::fits(0, 0) && !truetrophies::fits(30, 50));

    // A hook by key: the game's keys replace TROPHY_<n>, by number or by position (Platinum first).
    {
        truetrophies::Keys k;
        k.order = {"tundra", "ruins"};
        k.numbers = {2, 1};
        auto byNum = e;
        TCHECK(truetrophies::rekey(byNum, k) && byNum[0].id == "TROPHY_000" && byNum[1].id == "ruins" &&
               byNum[2].id == "tundra");
        k.numbers = {-1, -1};
        auto byPos = e;
        TCHECK(truetrophies::rekey(byPos, k) && byPos[1].id == "tundra" && byPos[2].id == "ruins");
        k.numbers = {2, 7};   // no trophy 7 on the page
        auto missing = e;
        TCHECK(!truetrophies::rekey(missing, k) && missing[1].id == "TROPHY_001");
        k.numbers = {2, 2};
        auto twice = e;
        TCHECK(!truetrophies::rekey(twice, k));
        k.order = {"a"};   // 1 key for 3 trophies: another version of the game
        k.numbers = {-1};
        auto other = e;
        TCHECK(!truetrophies::rekey(other, k));
        k.order = {"tundra", "ruins"};
        k.numbers = {2, 1};
        k.from = "gml_Script_trophy_init";
        auto keyed = e;
        truetrophies::rekey(keyed, k);
        const std::string kt = truetrophies::listText("/game/Undertale/trophies", "2026-12-21T00:00:00Z", "010080B00AD66000",
                                                      keyed, &k);
        TCHECK(kt.find("# ids: the game's own keys (order from gml_Script_trophy_init), by PSN number") != std::string::npos);
        TCHECK(kt.find("\nruins | A Prince Appears | Rescue Yukiko Amagi | hidden\n") != std::string::npos);
    }

    if (!failures) std::printf("truetrophies: all checks passed\n");
    return failures;
}
