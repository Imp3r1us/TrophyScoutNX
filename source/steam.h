#pragma once

// A game's Steam achievement list, fetched by TrophyScout itself (the R key on the game list; a menu picks the
// game when its name matches several on Steam), the way
// tools/fetch_steam.py does on a PC: the store's search finds the app from the game's name, the community page
// gives each achievement's id (api name), name, description and hidden flag, and the result is written as a
// reference list, lists/<TID>.txt, with the same header and lines. Only the game's name (or app id) is sent.
//
// This part is portable (no network): URLs, parsing and the list's text, so the tests run it on a PC. The
// download itself is in steam_switch.cpp (libcurl).
#include "reflist.h"

#include <map>
#include <string>
#include <vector>

namespace steam {

struct App {
    long long id = 0;
    std::string name;
};

std::string urlEncode(const std::string& s);
std::string searchUrl(const std::string& term);
std::string communityUrl(long long appid);

// The Switch title as a search term: trademark signs and platform suffixes dropped ("for Nintendo Switch",
// "Nintendo Switch Edition"), spaces collapsed.
std::string searchTerm(const std::string& switch_title);

// Lower-case ASCII letters and digits, one space apart (as fetch_steam.py's norm()).
std::string norm(const std::string& s);

// The store search's JSON ({"items": [{"id": 1497440, "name": "COCOON"}...]}).
bool parseSearch(const std::string& body, std::vector<App>& out, std::string& why);

// The app to use: the one exact title, or the only result. -1 when there is none or several (never guessed): why
// then lists the candidates.
int pick(const std::string& term, const std::vector<App>& apps, std::string& why);

// The community achievements page: one entry per achievement (archived ones left out), in the page's order.
// Older pages without the JSON give names and descriptions only.
std::vector<reflist::Entry> parseCommunity(const std::string& page);
std::string titleFromPage(const std::string& page);   // "<title>Steam Community :: COCOON :: ..." -> COCOON

// An id map (maps/<TID>.txt: "<list id> = <game key>" lines, '#' comments).
std::map<std::string, std::string> parseMap(const std::string& text);
// The map built into TrophyScout for a title (source/maps_builtin.h, from maps/ by tools/make_maps.py); "" if none.
// The console uses it when the SD card has no maps/<TID>.txt, so a downloaded list keeps the game's own keys.
std::string builtinMap(const std::string& tid);

// The reference list file, as fetch_steam.py writes it. retrieved: "2026-12-18T10:00:00Z".
std::string listText(long long appid, const std::string& name, const std::string& url, const std::string& retrieved,
                     const std::string& tid, std::vector<reflist::Entry> entries,
                     const std::map<std::string, std::string>& idmap);

// The console (steam_switch.cpp), with the network up only during each call.
// Steam's store search for a name: the candidates, in Steam's order (empty when nothing matches).
bool searchApps(const std::string& term, std::vector<App>& out, std::string& why);
// Downloads one app's achievements and writes lists/<tid>.txt (an older one kept as .txt.bak). tid: 16 hex
// digits. summary: one line for the screen and log.
bool fetchApp(const App& app, const std::string& tid, std::string& out_path, std::string& summary, std::string& why);

} // namespace steam
