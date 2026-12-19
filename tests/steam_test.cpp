// The console's Steam fetch, without the network: search answer, pick, community page, list text.
#include "reflist.h"
#include "steam.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
#define SCHECK(c)                                                        \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)
} // namespace

int runSteamTests() {
    SCHECK(steam::urlEncode("COCOON & Co") == "COCOON+%26+Co");
    SCHECK(steam::searchTerm("Hollow Knight\xE2\x84\xA2 for Nintendo Switch") == "Hollow Knight");
    SCHECK(steam::searchTerm("Blasphemous") == "Blasphemous");
    SCHECK(steam::norm("BALL x PIT!") == "ball x pit");

    std::vector<steam::App> apps;
    std::string why;
    SCHECK(steam::parseSearch("{\"total\":2,\"items\":[{\"type\":\"app\",\"name\":\"COCOON\",\"id\":1497440},"
                              "{\"type\":\"app\",\"name\":\"COCOON Soundtrack\",\"id\":2}]}", apps, why));
    SCHECK(apps.size() == 2 && apps[0].id == 1497440 && apps[1].name == "COCOON Soundtrack");
    SCHECK(steam::pick("Cocoon", apps, why) == 0);
    SCHECK(steam::pick("Coco", apps, why) == -1 && why.find("1497440") != std::string::npos);   // never guessed
    SCHECK(steam::pick("Coco", {apps[1]}, why) == 0);                                             // the only result
    SCHECK(!steam::parseSearch("<html>", apps, why));

    // The page keeps its achievements as escaped JSON inside a script.
    const std::string page =
        "<title>Steam Community :: COCOON :: Global Gameplay Stats</title><script>var x = \"["
        "{\\\"internal_key\\\":1,\\\"api_name\\\":\\\"ACH_CLK_MOON_4\\\",\\\"name\\\":\\\"Loophole Maneuvers\\\","
        "\\\"description\\\":\\\"Use the \\\\u00e9 cloak | well\\\",\\\"hidden\\\":true,\\\"groupid\\\":0},"
        "{\\\"internal_key\\\":2,\\\"api_name\\\":\\\"ACH_OLD\\\",\\\"name\\\":\\\"Gone\\\",\\\"archived\\\":true,\\\"groupid\\\":0},"
        "{\\\"internal_key\\\":3,\\\"api_name\\\":\\\"ACH_COMPLETE_GAME\\\",\\\"name\\\":\\\"The End\\\","
        "\\\"description\\\":\\\"Finish\\\",\\\"hidden\\\":false,\\\"groupid\\\":0}]\";</script>";
    const auto e = steam::parseCommunity(page);
    SCHECK(e.size() == 2 && e[0].id == "ACH_CLK_MOON_4" && e[0].hidden && e[1].name == "The End" && !e[1].hidden);
    SCHECK(e.size() == 2 && e[0].desc == "Use the \xC3\xA9 cloak | well");
    SCHECK(steam::titleFromPage(page) == "COCOON");
    const auto old = steam::parseCommunity("<h3>First <b>Steps</b></h3>\n <h5>Finish the tutorial</h5><h3>X</h3>");
    SCHECK(old.size() == 1 && old[0].name == "First Steps" && old[0].desc == "Finish the tutorial" && old[0].id.empty());

    // Built-in maps (0.16.3): the console's own Steam download keeps SUPERHOT's game keys without maps/ on the SD.
    {
        const auto bm = steam::parseMap(steam::builtinMap("01001a500e8b4000"));
        SCHECK(bm.count("ACH_JUMP_KILL") && bm.at("ACH_JUMP_KILL") == "jump_kill");
        SCHECK(bm.count("ACH_SUBWAY") && bm.at("ACH_SUBWAY") == "subway");
        SCHECK(steam::builtinMap("0100000000000000").empty());
    }
    const auto map = steam::parseMap("# SUPERHOT\nACH_BULLET_SHOT = bullet_to_bullet\nbad line\n");
    SCHECK(map.size() == 1 && map.at("ACH_BULLET_SHOT") == "bullet_to_bullet");
    const std::string t = steam::listText(1497440, "COCOON", steam::communityUrl(1497440), "2026-12-18T10:00:00Z",
                                          "01002E700C366000", e, {{"ACH_COMPLETE_GAME", "Game_Completed"}});
    reflist::List l;
    SCHECK(reflist::parse(t, l, why));
    SCHECK(l.source == "Steam 1497440 COCOON" && l.metaValue("tid") == "01002E700C366000" && l.metaValue("appid") == "1497440");
    SCHECK(l.entries.size() == 2 && l.entries[0].desc == "Use the \xC3\xA9 cloak / well" && l.entries[0].hidden &&
           l.entries[1].id == "Game_Completed");

    std::printf(g_fail ? "steam: %d FAILURE(S)\n" : "steam: all checks passed\n", g_fail);
    return g_fail;
}
